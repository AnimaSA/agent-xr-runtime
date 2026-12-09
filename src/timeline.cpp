#include "runtime.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_set>

namespace agentxr
{
namespace
{
using Json = protocol::Json;

struct PosePatch
{
	std::optional<Vec3> position;
	std::optional<Quat> orientation;
	std::optional<bool> positionValid;
	std::optional<bool> orientationValid;
	std::optional<bool> positionTracked;
	std::optional<bool> orientationTracked;
};

struct ControllerPatch
{
	std::optional<bool> active;
	std::unordered_map<std::string, bool> buttons;
	std::unordered_map<std::string, bool> touches;
	std::optional<float> trigger;
	std::optional<float> squeeze;
	std::optional<XrVector2f> thumbstick;
};

struct StatePatch
{
	std::optional<bool> focused;
	std::optional<PosePatch> head;
	std::optional<PosePatch> leftGrip;
	std::optional<PosePatch> rightGrip;
	std::optional<ControllerPatch> left;
	std::optional<ControllerPatch> right;
};

struct Keyframe
{
	int64_t timeNs = 0;
	Interpolation interpolation = Interpolation::Linear;
	StatePatch patch;
};

bool HasOnly(const Json& object, std::initializer_list<std::string_view> allowed, std::string& error)
{
	if (!object.is_object())
	{
		error = "expected object";
		return false;
	}
	for (const auto& [name, value] : object.items())
	{
		if (std::find(allowed.begin(), allowed.end(), name) == allowed.end())
		{
			error = "unknown field: " + name;
			return false;
		}
	}
	return true;
}

bool Number(const Json& value, double& result)
{
	if (!value.is_number())
	{
		return false;
	}
	result = value.get<double>();
	return std::isfinite(result);
}

bool Bool(const Json& value, bool& result)
{
	if (!value.is_boolean())
	{
		return false;
	}
	result = value.get<bool>();
	return true;
}

bool ParseVec3(const Json& value, Vec3& result)
{
	if (!value.is_array() || value.size() != 3)
	{
		return false;
	}
	double values[3]{};
	for (size_t index = 0; index < 3; ++index)
	{
		if (!Number(value[index], values[index]) || std::fabs(values[index]) > 10000.0)
		{
			return false;
		}
	}
	result = {static_cast<float>(values[0]), static_cast<float>(values[1]), static_cast<float>(values[2])};
	return true;
}

bool ParseQuat(const Json& value, Quat& result)
{
	if (!value.is_array() || value.size() != 4)
	{
		return false;
	}
	double values[4]{};
	for (size_t index = 0; index < 4; ++index)
	{
		if (!Number(value[index], values[index]))
		{
			return false;
		}
	}
	const double length = std::sqrt(values[0] * values[0] + values[1] * values[1] + values[2] * values[2] + values[3] * values[3]);
	if (!std::isfinite(length) || length < 1.0e-8 || std::fabs(length - 1.0) > 0.01)
	{
		return false;
	}
	result = {static_cast<float>(values[0]), static_cast<float>(values[1]), static_cast<float>(values[2]), static_cast<float>(values[3])};
	return true;
}

bool ParsePosePatch(const Json& value, PosePatch& result, std::string& error, bool requireComplete)
{
	if (!HasOnly(value, {"position", "orientation", "positionValid", "orientationValid", "positionTracked", "orientationTracked"}, error))
	{
		return false;
	}
	if (value.empty() && requireComplete)
	{
		error = "pose must contain position and orientation";
		return false;
	}
	if (value.contains("position"))
	{
		Vec3 position;
		if (!ParseVec3(value.at("position"), position))
		{
			error = "position must contain three finite numbers";
			return false;
		}
		result.position = position;
	}
	if (value.contains("orientation"))
	{
		Quat orientation;
		if (!ParseQuat(value.at("orientation"), orientation))
		{
			error = "orientation must contain nonzero finite quaternion";
			return false;
		}
		result.orientation = orientation;
	}
	if (requireComplete && (!result.position.has_value() || !result.orientation.has_value()))
	{
		error = "pose must contain position and orientation";
		return false;
	}
	const auto parseFlag = [&](const char* name, std::optional<bool>& destination) -> bool
	{
		if (!value.contains(name))
		{
			return true;
		}
		bool flag = false;
		if (!Bool(value.at(name), flag))
		{
			error = std::string(name) + " must be boolean";
			return false;
		}
		destination = flag;
		return true;
	};
	return parseFlag("positionValid", result.positionValid) && parseFlag("orientationValid", result.orientationValid) && parseFlag("positionTracked", result.positionTracked) && parseFlag("orientationTracked", result.orientationTracked);
}

bool ParseControllerPatch(const Json& value, ControllerPatch& result, std::string& error, bool requireComplete)
{
	if (!HasOnly(value, {"active", "buttons", "touches", "trigger", "squeeze", "thumbstick"}, error))
	{
		return false;
	}
	if (value.contains("active"))
	{
		bool active = false;
		if (!Bool(value.at("active"), active))
		{
			error = "active must be boolean";
			return false;
		}
		result.active = active;
	}
	const auto parseDigital = [&](const char* name, std::unordered_map<std::string, bool>& destination) -> bool
	{
		if (!value.contains(name))
		{
			return true;
		}
		if (!value.at(name).is_object())
		{
			error = std::string(name) + " must be object";
			return false;
		}
		for (const auto& [key, item] : value.at(name).items())
		{
			bool state = false;
			if (!Bool(item, state))
			{
				error = std::string(name) + " values must be boolean";
				return false;
			}
			destination[key] = state;
		}
		return true;
	};
	if (!parseDigital("buttons", result.buttons) || !parseDigital("touches", result.touches))
	{
		return false;
	}
	const auto parseScalar = [&](const char* name, std::optional<float>& destination, float minimum, float maximum) -> bool
	{
		if (!value.contains(name))
		{
			return true;
		}
		double number = 0.0;
		if (!Number(value.at(name), number) || number < minimum || number > maximum)
		{
			error = std::string(name) + " outside allowed range";
			return false;
		}
		destination = static_cast<float>(number);
		return true;
	};
	if (!parseScalar("trigger", result.trigger, 0.0f, 1.0f) || !parseScalar("squeeze", result.squeeze, 0.0f, 1.0f))
	{
		return false;
	}
	if (value.contains("thumbstick"))
	{
		const Json& stick = value.at("thumbstick");
		if (!stick.is_array() || stick.size() != 2)
		{
			error = "thumbstick must contain two values";
			return false;
		}
		double x = 0.0;
		double y = 0.0;
		if (!Number(stick[0], x) || !Number(stick[1], y) || x < -1.0 || x > 1.0 || y < -1.0 || y > 1.0)
		{
			error = "thumbstick values outside allowed range";
			return false;
		}
		result.thumbstick = XrVector2f{static_cast<float>(x), static_cast<float>(y)};
	}
	if (requireComplete && result.active == std::nullopt)
	{
		result.active = true;
	}
	return true;
}

bool ParseStatePatch(const Json& value, StatePatch& result, std::string& error, bool requireComplete)
{
	if (!HasOnly(value, {"head", "left", "right", "focused"}, error))
	{
		return false;
	}
	if (value.contains("focused"))
	{
		bool focused = true;
		if (!Bool(value.at("focused"), focused))
		{
			error = "focused must be Boolean";
			return false;
		}
		result.focused = focused;
	}
	if (value.contains("head"))
	{
		PosePatch patch;
		if (!ParsePosePatch(value.at("head"), patch, error, requireComplete))
		{
			return false;
		}
		result.head = std::move(patch);
	}
	else if (requireComplete)
	{
		error = "missing head";
		return false;
	}
	const auto parseHand = [&](const char* key, bool left, std::optional<ControllerPatch>& controller, std::optional<PosePatch>& grip) -> bool
	{
		if (!value.contains(key))
		{
			if (requireComplete)
			{
				error = std::string("missing ") + key;
				return false;
			}
			return true;
		}
		const Json& hand = value.at(key);
		if (!hand.is_object())
		{
			error = std::string(key) + " must be object";
			return false;
		}
		if (!HasOnly(hand, {"grip", "active", "buttons", "touches", "trigger", "squeeze", "thumbstick"}, error))
		{
			return false;
		}
		if (!hand.contains("grip") && requireComplete)
		{
			error = std::string(key) + " requires grip";
			return false;
		}
		if (hand.contains("grip"))
		{
			PosePatch patch;
			if (!ParsePosePatch(hand.at("grip"), patch, error, requireComplete))
			{
				return false;
			}
			grip = std::move(patch);
		}
		Json input = hand;
		input.erase("grip");
		ControllerPatch patch;
		if (!ParseControllerPatch(input, patch, error, requireComplete))
		{
			return false;
		}
		controller = std::move(patch);
		return true;
	};
	return parseHand("left", true, result.left, result.leftGrip) && parseHand("right", false, result.right, result.rightGrip);
}

bool ParseInterpolation(const Json& value, Interpolation& result, std::string& error)
{
	if (!value.is_string())
	{
		error = "interpolation must be string";
		return false;
	}
	const std::string name = value.get<std::string>();
	if (name == "step") result = Interpolation::Step;
	else if (name == "linear") result = Interpolation::Linear;
	else if (name == "ease_in") result = Interpolation::EaseIn;
	else if (name == "ease_out") result = Interpolation::EaseOut;
	else if (name == "ease_in_out") result = Interpolation::EaseInOut;
	else
	{
		error = "unsupported interpolation";
		return false;
	}
	return true;
}

bool QuantizeSeconds(const Json& value, int64_t& result, std::string& error)
{
	double seconds = 0.0;
	if (!Number(value, seconds) || seconds < 0.0 || seconds > 120.0)
	{
		error = "timestamp must be finite and between zero and 120 seconds";
		return false;
	}
	const long double nanos = static_cast<long double>(seconds) * 1000000000.0L;
	if (nanos > static_cast<long double>(std::numeric_limits<int64_t>::max()))
	{
		error = "timestamp overflow";
		return false;
	}
	result = static_cast<int64_t>(std::llround(nanos));
	return true;
}

void ApplyPose(TrackedPose& destination, const PosePatch& patch)
{
	if (patch.position.has_value()) destination.position = *patch.position;
	if (patch.orientation.has_value()) destination.orientation = *patch.orientation;
	if (patch.positionValid.has_value()) destination.positionValid = *patch.positionValid;
	if (patch.orientationValid.has_value()) destination.orientationValid = *patch.orientationValid;
	if (patch.positionTracked.has_value()) destination.positionTracked = *patch.positionTracked;
	if (patch.orientationTracked.has_value()) destination.orientationTracked = *patch.orientationTracked;
}

uint8_t ButtonIndex(bool left, std::string_view key)
{
	if (left)
	{
		if (key == "x") return 0;
		if (key == "y") return 1;
		if (key == "menu") return 2;
		if (key == "thumbstick") return 3;
	}
	else
	{
		if (key == "a") return 0;
		if (key == "b") return 1;
		if (key == "thumbstick") return 2;
	}
	return UINT8_MAX;
}

uint8_t TouchIndex(std::string_view key)
{
	if (key == "x") return 0;
	if (key == "y") return 1;
	if (key == "a") return 0;
	if (key == "b") return 1;
	if (key == "thumbstick") return 2;
	if (key == "trigger") return 3;
	if (key == "thumbrest") return 4;
	return UINT8_MAX;
}

bool ApplyController(ControllerState& destination, const ControllerPatch& patch, bool left, std::string& error)
{
	if (patch.active.has_value()) destination.active = *patch.active;
	for (const auto& [key, value] : patch.buttons)
	{
		const uint8_t index = ButtonIndex(left, key);
		if (index == UINT8_MAX)
		{
			error = "unsupported button: " + key;
			return false;
		}
		destination.buttons[index] = value;
	}
	for (const auto& [key, value] : patch.touches)
	{
		const uint8_t index = TouchIndex(key);
		if (index == UINT8_MAX)
		{
			error = "unsupported touch: " + key;
			return false;
		}
		destination.touches[index] = value;
	}
	if (patch.trigger.has_value()) destination.trigger = *patch.trigger;
	if (patch.squeeze.has_value()) destination.squeeze = *patch.squeeze;
	if (patch.thumbstick.has_value()) destination.thumbstick = *patch.thumbstick;
	return true;
}

bool ApplyPatch(SimState& destination, const StatePatch& patch, std::string& error)
{
	if (patch.focused.has_value())
	{
		destination.focused = *patch.focused;
	}
	if (patch.head.has_value()) ApplyPose(destination.head, *patch.head);
	if (patch.leftGrip.has_value()) ApplyPose(destination.leftGrip, *patch.leftGrip);
	if (patch.rightGrip.has_value()) ApplyPose(destination.rightGrip, *patch.rightGrip);
	if (patch.left.has_value() && !ApplyController(destination.left, *patch.left, true, error)) return false;
	if (patch.right.has_value() && !ApplyController(destination.right, *patch.right, false, error)) return false;
	const TrackedPose* poses[] = {&destination.head, &destination.leftGrip, &destination.rightGrip};
	for (const TrackedPose* pose : poses)
	{
		if ((pose->positionTracked && !pose->positionValid) || (pose->orientationTracked && !pose->orientationValid))
		{
			error = "tracked pose component must also be valid";
			return false;
		}
	}
	return true;
}

float Ease(Interpolation interpolation, float alpha)
{
	switch (interpolation)
	{
	case Interpolation::Step: return 1.0f;
	case Interpolation::Linear: return alpha;
	case Interpolation::EaseIn: return alpha * alpha;
	case Interpolation::EaseOut: return 1.0f - (1.0f - alpha) * (1.0f - alpha);
	case Interpolation::EaseInOut: return alpha * alpha * (3.0f - 2.0f * alpha);
	}
	return alpha;
}

Quat Nlerp(Quat a, Quat b, float alpha)
{
	const float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
	if (dot < 0.0f)
	{
		b.x = -b.x;
		b.y = -b.y;
		b.z = -b.z;
		b.w = -b.w;
	}
	Quat result{a.x + (b.x - a.x) * alpha, a.y + (b.y - a.y) * alpha, a.z + (b.z - a.z) * alpha, a.w + (b.w - a.w) * alpha};
	const float length = std::sqrt(result.x * result.x + result.y * result.y + result.z * result.z + result.w * result.w);
	if (length < 1.0e-8f) return a;
	result.x /= length;
	result.y /= length;
	result.z /= length;
	result.w /= length;
	return result;
}

TrackedPose InterpolatePose(const TrackedPose& a, const TrackedPose& b, float alpha)
{
	TrackedPose result = a;
	if (a.position.x == b.position.x && a.position.y == b.position.y && a.position.z == b.position.z && a.orientation.x == b.orientation.x && a.orientation.y == b.orientation.y && a.orientation.z == b.orientation.z && a.orientation.w == b.orientation.w)
	{
		return result;
	}
	result.position = {a.position.x + (b.position.x - a.position.x) * alpha, a.position.y + (b.position.y - a.position.y) * alpha, a.position.z + (b.position.z - a.position.z) * alpha};
	result.orientation = Nlerp(a.orientation, b.orientation, alpha);
	return result;
}

bool ButtonValue(const ControllerState& state, size_t index)
{
	return index < state.buttons.size() && state.buttons[index];
}

void RecordDigitalChanges(TimelineEpoch& epoch, int64_t offset, const SimState& before, const SimState& after)
{
	for (size_t index = 0; index < after.left.buttons.size(); ++index)
	{
		if (ButtonValue(before.left, index) != ButtonValue(after.left, index)) epoch.digitalChanges.push_back({offset, true, static_cast<uint8_t>(index), ButtonValue(before.left, index), ButtonValue(after.left, index)});
	}
	for (size_t index = 0; index < after.right.buttons.size(); ++index)
	{
		if (ButtonValue(before.right, index) != ButtonValue(after.right, index)) epoch.digitalChanges.push_back({offset, false, static_cast<uint8_t>(index), ButtonValue(before.right, index), ButtonValue(after.right, index)});
	}
}

void ApplyImpliedTouches(ControllerState& controller, bool left)
{
	controller.touches[0] = controller.touches[0] || controller.buttons[0];
	controller.touches[1] = controller.touches[1] || controller.buttons[1];
	controller.touches[2] = controller.touches[2] || controller.buttons[left ? 3 : 2] || controller.thumbstick.x != 0.0f || controller.thumbstick.y != 0.0f;
	controller.touches[3] = controller.touches[3] || controller.trigger > 0.0f;
}

// Oculus Touch cannot press, pull or deflect a control without touching it, so effective touch is authored touch or implied touch.
void ApplyImpliedTouches(SimState& state)
{
	ApplyImpliedTouches(state.left, true);
	ApplyImpliedTouches(state.right, false);
}

SimState EvaluateEpoch(const TimelineEpoch& epoch, int64_t offset)
{
	const auto next = std::upper_bound(epoch.samples.begin(), epoch.samples.end(), offset, [](int64_t value, const TimelineSample& sample) { return value < sample.offsetNs; });
	if (next == epoch.samples.begin())
	{
		return epoch.samples.front().state;
	}
	const TimelineSample& previous = *(next - 1);
	if (next == epoch.samples.end() || next->interpolation == Interpolation::Step)
	{
		return previous.state;
	}
	const float alpha = Ease(next->interpolation, static_cast<float>(static_cast<double>(offset - previous.offsetNs) / static_cast<double>(next->offsetNs - previous.offsetNs)));
	SimState result = previous.state;
	result.head = InterpolatePose(previous.state.head, next->state.head, alpha);
	result.leftGrip = InterpolatePose(previous.state.leftGrip, next->state.leftGrip, alpha);
	result.rightGrip = InterpolatePose(previous.state.rightGrip, next->state.rightGrip, alpha);
	return result;
}

bool ValidCaptureLabel(const std::string& label)
{
	if (label.empty() || label.size() > 64 || label.front() == '.')
	{
		return false;
	}
	for (const char character : label)
	{
		const bool allowed = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') || character == '_' || character == '-' || character == '.';
		if (!allowed)
		{
			return false;
		}
	}
	return true;
}

// captures: [{"timeSeconds": 1.2, "label": "swing_peak"}]. Label is optional (defaults to capture<index>), filename-safe, and unique.
bool ParseCapturePoints(const Json& value, int64_t durationNs, std::vector<CapturePoint>& result, std::string& error)
{
	if (!value.is_array() || value.size() > kMaxCapturePoints)
	{
		error = "captures must be array with at most " + std::to_string(kMaxCapturePoints) + " entries";
		return false;
	}
	std::unordered_set<std::string> labels;
	for (const Json& item : value)
	{
		if (!HasOnly(item, {"timeSeconds", "label"}, error))
		{
			error = "captures[" + std::to_string(result.size()) + "]: " + error;
			return false;
		}
		CapturePoint point;
		point.index = static_cast<uint32_t>(result.size());
		if (!item.contains("timeSeconds") || !QuantizeSeconds(item.at("timeSeconds"), point.offsetNs, error) || point.offsetNs > durationNs)
		{
			error = "captures[" + std::to_string(point.index) + "]: timeSeconds must be within [0, durationSeconds]";
			return false;
		}
		if (item.contains("label"))
		{
			if (!item.at("label").is_string() || !ValidCaptureLabel(item.at("label").get<std::string>()))
			{
				error = "captures[" + std::to_string(point.index) + "]: label must be 1-64 characters of A-Z a-z 0-9 _ - . and not start with .";
				return false;
			}
			point.label = item.at("label").get<std::string>();
		}
		else
		{
			point.label = "capture" + std::to_string(point.index);
		}
		if (!labels.insert(point.label).second)
		{
			error = "captures[" + std::to_string(point.index) + "]: duplicate label " + point.label;
			return false;
		}
		result.push_back(std::move(point));
	}
	return true;
}

std::shared_ptr<TimelineEpoch> CompileTimeline(const Json& input, std::string& error)
{
	if (!HasOnly(input, {"schemaVersion", "durationSeconds", "interpolation", "initial", "keyframes", "captures"}, error)) return {};
	if (!input.contains("schemaVersion") || !input.at("schemaVersion").is_number_integer() || input.at("schemaVersion").get<int>() != 1)
	{
		error = "schemaVersion must be 1";
		return {};
	}
	double durationSeconds = 0.0;
	if (!input.contains("durationSeconds") || !Number(input.at("durationSeconds"), durationSeconds) || durationSeconds <= 0.0 || durationSeconds > 120.0)
	{
		error = "durationSeconds must be in (0,120]";
		return {};
	}
	int64_t durationNs = static_cast<int64_t>(std::llround(durationSeconds * 1000000000.0));
	if (durationNs <= 0)
	{
		error = "durationSeconds is below one nanosecond";
		return {};
	}
	Interpolation interpolation = Interpolation::Linear;
	if (input.contains("interpolation") && !ParseInterpolation(input.at("interpolation"), interpolation, error)) return {};
	if (!input.contains("initial") || !input.at("initial").is_object())
	{
		error = "initial is required";
		return {};
	}
	StatePatch initialPatch;
	if (!ParseStatePatch(input.at("initial"), initialPatch, error, true)) return {};
	SimState state = DefaultSimState();
	if (!ApplyPatch(state, initialPatch, error))
	{
		error = error.empty() ? "initial state invalid" : error;
		return {};
	}
	if (!input.contains("keyframes") || !input.at("keyframes").is_array() || input.at("keyframes").size() > 10000)
	{
		error = "keyframes must be array with at most 10000 entries";
		return {};
	}
	std::vector<Keyframe> keyframes;
	keyframes.reserve(input.at("keyframes").size());
	int64_t previousTime = -1;
	for (const Json& item : input.at("keyframes"))
	{
		if (!HasOnly(item, {"timeSeconds", "interpolation", "state"}, error)) return {};
		if (!item.contains("timeSeconds") || !item.contains("state"))
		{
			error = "keyframe requires timeSeconds and state";
			return {};
		}
		Keyframe frame;
		if (!QuantizeSeconds(item.at("timeSeconds"), frame.timeNs, error) || frame.timeNs > durationNs || frame.timeNs <= previousTime)
		{
			if (error.empty()) error = "keyframe times must be strictly increasing and within duration";
			return {};
		}
		previousTime = frame.timeNs;
		frame.interpolation = interpolation;
		if (item.contains("interpolation") && !ParseInterpolation(item.at("interpolation"), frame.interpolation, error)) return {};
		if (!ParseStatePatch(item.at("state"), frame.patch, error, false)) return {};
		keyframes.push_back(std::move(frame));
	}
	if (keyframes.empty())
	{
		error = "keyframes must not be empty";
		return {};
	}
	std::vector<CapturePoint> captures;
	if (input.contains("captures") && !ParseCapturePoints(input.at("captures"), durationNs, captures, error)) return {};
	auto epoch = std::make_shared<TimelineEpoch>();
	epoch->durationNs = durationNs;
	epoch->captures = std::move(captures);
	epoch->samples.push_back({0, Interpolation::Step, state});
	for (const Keyframe& frame : keyframes)
	{
		const SimState start = state;
		SimState target = state;
		if (!ApplyPatch(target, frame.patch, error))
		{
			if (error.empty()) error = "keyframe state invalid";
			return {};
		}
		RecordDigitalChanges(*epoch, frame.timeNs, start, target);
		if (epoch->digitalChanges.size() + epoch->samples.size() > 100000)
		{
			error = "compiled timeline exceeds 100000 samples and transitions";
			return {};
		}
		if (epoch->samples.back().offsetNs == frame.timeNs)
		{
			epoch->samples.back().interpolation = frame.interpolation;
			epoch->samples.back().state = target;
		}
		else
		{
			epoch->samples.push_back({frame.timeNs, frame.interpolation, target});
		}
		state = target;
	}
	if (epoch->samples.size() + epoch->digitalChanges.size() > 100000)
	{
		error = "compiled timeline exceeds 100000 samples and transitions";
		return {};
	}
	return epoch;
}

Json PoseJson(const TrackedPose& pose)
{
	return {{"position", {pose.position.x, pose.position.y, pose.position.z}}, {"orientation", {pose.orientation.x, pose.orientation.y, pose.orientation.z, pose.orientation.w}}, {"positionValid", pose.positionValid}, {"orientationValid", pose.orientationValid}, {"positionTracked", pose.positionTracked}, {"orientationTracked", pose.orientationTracked}};
}

Json ControllerJson(const ControllerState& state, bool left)
{
	Json buttons = Json::object();
	if (left)
	{
		buttons["x"] = state.buttons[0];
		buttons["y"] = state.buttons[1];
		buttons["menu"] = state.buttons[2];
		buttons["thumbstick"] = state.buttons[3];
	}
	else
	{
		buttons["a"] = state.buttons[0];
		buttons["b"] = state.buttons[1];
		buttons["thumbstick"] = state.buttons[2];
	}
	Json touches = Json::object();
	if (left)
	{
		touches["x"] = state.touches[0];
		touches["y"] = state.touches[1];
	}
	else
	{
		touches["a"] = state.touches[0];
		touches["b"] = state.touches[1];
	}
	touches["thumbstick"] = state.touches[2];
	touches["trigger"] = state.touches[3];
	touches["thumbrest"] = state.touches[4];
	return {{"active", state.active}, {"buttons", buttons}, {"touches", touches}, {"trigger", state.trigger}, {"squeeze", state.squeeze}, {"thumbstick", {state.thumbstick.x, state.thumbstick.y}}};
}

Json StateJson(const SimState& state)
{
	return {{"focused", state.focused}, {"head", PoseJson(state.head)}, {"leftGrip", PoseJson(state.leftGrip)}, {"rightGrip", PoseJson(state.rightGrip)}, {"left", ControllerJson(state.left, true)}, {"right", ControllerJson(state.right, false)}};
}

Json FrameJson(const FrameRecord& frame)
{
	return {{"frameId", frame.id}, {"timelineId", frame.timelineId}, {"timelineStart", frame.timelineStart}, {"displayTime", frame.displayTime}, {"period", frame.period}, {"focused", frame.focused}, {"layerCount", frame.layerCount}, {"waited", frame.waited}, {"begun", frame.begun}, {"ended", frame.ended}, {"composed", frame.composed}, {"composeResult", frame.composeResult}, {"discarded", frame.discarded}, {"presentAttempted", frame.presentAttempted}, {"presented", frame.presented}, {"presentOccluded", frame.presentOccluded}, {"presentStillDrawing", frame.presentStillDrawing}, {"presentResult", frame.presentResult}, {"late", frame.late}, {"missedPeriods", frame.missedPeriods}, {"authoredSamples", frame.authoredSamples}, {"appliedSamples", frame.appliedSamples}, {"observedSamples", frame.observedSamples}};
}

Json ActionSyncJson(const ActionSyncRecord& record)
{
	return {{"time", record.time}, {"focused", record.focused}, {"result", static_cast<int32_t>(record.result)}, {"leftActive", record.leftActive}, {"rightActive", record.rightActive}, {"leftTrigger", record.leftTrigger}, {"rightTrigger", record.rightTrigger}, {"leftSqueeze", record.leftSqueeze}, {"rightSqueeze", record.rightSqueeze}, {"leftThumbstick", {record.leftThumbstick.x, record.leftThumbstick.y}}, {"rightThumbstick", {record.rightThumbstick.x, record.rightThumbstick.y}}, {"leftButtons", record.leftButtons}, {"rightButtons", record.rightButtons}, {"observedSamples", record.observedSamples}, {"unobservedDigitalTransitions", record.unobservedDigitalTransitions}};
}

Json HapticJson(const HapticRecord& record)
{
	return {{"time", record.time}, {"hand", record.left ? "left" : "right"}, {"amplitude", record.amplitude}, {"frequency", record.frequency}, {"duration", record.duration}, {"stopped", record.stopped}};
}

Json ReportJson(const RunReport& report, size_t cursor, size_t limit, bool summary = false)
{
	Json result = {{"timelineId", report.timelineId}, {"status", report.status}, {"error", report.error}, {"authoredStart", report.authoredStart}, {"authoredEnd", report.authoredEnd}, {"actualFirstFrame", report.actualFirstFrame}, {"actualLastFrame", report.actualLastFrame}, {"framePeriod", report.framePeriod}, {"maxFrameGap", report.maxFrameGap}, {"plannedSamples", report.plannedSamples}, {"appliedSamples", report.appliedSamples}, {"observedSamples", report.observedSamples}, {"unobservedDigitalTransitions", report.unobservedDigitalTransitions}, {"lateSampleCount", report.lateSampleCount}, {"missedFrameCount", report.missedFrameCount}, {"validityTransitions", report.validityTransitions}, {"trackingTransitions", report.trackingTransitions}, {"focusTransitions", report.focusTransitions}, {"overflow", report.overflow}, {"undersampled", report.undersampled}, {"submittedFrameId", report.submittedFrameId}, {"composedFrameId", report.composedFrameId}, {"presentedFrameId", report.presentedFrameId}};
	const size_t end = std::min(cursor + limit, report.frames.size());
	result["cursor"] = cursor;
	result["nextCursor"] = end < report.frames.size() ? Json(end) : Json(nullptr);
	result["totalFrames"] = report.frames.size();
	result["totalActionSyncs"] = report.actionSyncs.size();
	if (summary)
	{
		// Summary: counters, haptics and captures only; frames and action syncs stay paged behind summary=false.
		result["nextCursor"] = nullptr;
		result["haptics"] = Json::array();
		for (const HapticRecord& haptic : report.haptics) result["haptics"].push_back(HapticJson(haptic));
		return result;
	}
	result["frames"] = Json::array();
	for (size_t index = cursor; index < end; ++index) result["frames"].push_back(FrameJson(report.frames[index]));
	result["actionSyncs"] = Json::array();
	for (const ActionSyncRecord& action : report.actionSyncs) result["actionSyncs"].push_back(ActionSyncJson(action));
	result["haptics"] = Json::array();
	for (const HapticRecord& haptic : report.haptics) result["haptics"].push_back(HapticJson(haptic));
	return result;
}

} // namespace

XrTime Session::ValidateTime(XrTime time) const
{
	return time > 0 && time <= instance->clock.Now() + 10000000000LL ? time : 0;
}

SimState Session::StateAt(XrTime time, std::shared_ptr<const TimelineEpoch>* selectedEpoch) const
{
	std::lock_guard lock(mutex);
	return StateAtLocked(time, selectedEpoch);
}

SimState Session::StateAtLocked(XrTime time, std::shared_ptr<const TimelineEpoch>* selectedEpoch) const
{
	const auto neutralize = [](SimState& result)
	{
		result.focused = true;
		result.left.buttons.fill(false);
		result.right.buttons.fill(false);
		result.left.touches.fill(false);
		result.right.touches.fill(false);
		result.left.trigger = 0.0f;
		result.right.trigger = 0.0f;
		result.left.squeeze = 0.0f;
		result.right.squeeze = 0.0f;
		result.left.thumbstick = {0.0f, 0.0f};
		result.right.thumbstick = {0.0f, 0.0f};
		result.left.active = true;
		result.right.active = true;
	};
	std::shared_ptr<const TimelineEpoch> epoch;
	XrTime startTime = 0;
	bool current = false;
	if (activeEpoch != nullptr && timelineStart > 0 && time >= timelineStart)
	{
		epoch = activeEpoch;
		startTime = timelineStart;
		current = true;
	}
	else
	{
		for (auto it = retainedEpochs.rbegin(); it != retainedEpochs.rend(); ++it)
		{
			if (it->epoch != nullptr && it->startTime > 0 && time >= it->startTime)
			{
				epoch = it->epoch;
				startTime = it->startTime;
				break;
			}
		}
	}
	SimState result;
	if (epoch != nullptr)
	{
		const int64_t offset = std::max<int64_t>(0, std::min<int64_t>(epoch->durationNs, time - startTime));
		result = EvaluateEpoch(*epoch, offset);
		if (current && inputsNeutralized)
		{
			neutralize(result);
		}
		if (selectedEpoch != nullptr)
		{
			*selectedEpoch = epoch;
		}
	}
	else
	{
		if (selectedEpoch != nullptr)
		{
			selectedEpoch->reset();
		}
		result = previousFallbackState.has_value() ? previousFallbackState.value() : fallbackState;
		if (inputsNeutralized)
		{
			neutralize(result);
		}
	}
	ApplyImpliedTouches(result);
	return result;
}

void Session::PruneRetainedEpochs()
{
	// Abandoned frames (IsAbandonedFrameLocked) never pin an epoch: the application will not end them, so waiting on them
	// kept every later epoch alive and refused the next submit with "four unreleased timeline epochs retained".
	auto hasOutstandingFrame = [this](uint64_t barrierFrameId)
	{
		for (uint64_t frameId : waitedFrameIds)
		{
			if (frameId <= barrierFrameId && !IsAbandonedFrameLocked(frameId))
			{
				return true;
			}
		}
		for (uint64_t frameId : begunFrameIds)
		{
			if (frameId <= barrierFrameId && !IsAbandonedFrameLocked(frameId))
			{
				return true;
			}
		}
		for (const FrameRecord& frame : frames)
		{
			if (frame.id <= barrierFrameId && frame.begun && !frame.ended && !frame.discarded && !IsAbandonedFrameLocked(frame.id))
			{
				return true;
			}
		}
		return false;
	};
	for (auto it = retainedEpochs.begin(); it != retainedEpochs.end();)
	{
		if (!hasOutstandingFrame(it->barrierFrameId))
		{
			it = retainedEpochs.erase(it);
		}
		else
		{
			++it;
		}
	}
}

bool Session::IsAbandonedFrameLocked(uint64_t id) const
{
	return newestEndedFrameId > kAbandonedFrameDepth && id + kAbandonedFrameDepth < newestEndedFrameId;
}

void Session::ReclaimAbandonedWaitedFramesLocked()
{
	bool changed = false;
	for (auto it = waitedFrameIds.begin(); it != waitedFrameIds.end();)
	{
		if (!IsAbandonedFrameLocked(*it))
		{
			++it;
			continue;
		}
		const uint64_t id = *it;
		for (FrameRecord& frame : frames)
		{
			if (frame.id == id)
			{
				frame.discarded = true;
				break;
			}
		}
		it = waitedFrameIds.erase(it);
		++reclaimedFrames;
		changed = true;
	}
	if (changed)
	{
		RefreshFrameAliases();
	}
}

uint32_t Session::AbandonedFrameCountLocked() const
{
	uint32_t count = 0;
	for (uint64_t id : waitedFrameIds)
	{
		count += IsAbandonedFrameLocked(id) ? 1u : 0u;
	}
	for (uint64_t id : begunFrameIds)
	{
		count += IsAbandonedFrameLocked(id) ? 1u : 0u;
	}
	return count;
}

bool Session::ActivatePendingTimeline(XrTime startTime)
{
	if (pendingEpoch == nullptr)
	{
		return true;
	}
	PruneRetainedEpochs();
	const bool retainActive = activeEpoch != nullptr && timelineStart > 0;
	if (retainActive && retainedEpochs.size() >= 4)
	{
		return false;
	}
	std::shared_ptr<const TimelineEpoch> next = std::move(pendingEpoch);
	pendingTimelineId = 0;
	if (activeEpoch != nullptr)
	{
		completedReports.emplace_back(activeEpoch->id, std::move(report));
		if (completedReports.size() > 4)
		{
			completedReports.pop_front();
		}
		if (retainActive)
		{
			retainedEpochs.push_back({timelineStart, frameId, activeEpoch});
		}
	}
	if (!previousFallbackState.has_value())
	{
		previousFallbackState = fallbackState;
	}
	activeEpoch = std::move(next);
	timelineStart = startTime;
	canceledAt.reset();
	inputsNeutralized = false;
	neutralizePending = false;
	fallbackState = activeEpoch->samples.front().state;
	lastPublishedState = fallbackState;
	lastSyncTime = 0;
	report = NewReport(*activeEpoch, "running");
	report.authoredStart = startTime;
	return true;
}

XrResult Session::SubmitTimeline(const Json& timeline, const std::string& captureRoot, uint64_t& timelineId, std::string& error)
{
	std::shared_ptr<TimelineEpoch> compiled = CompileTimeline(timeline, error);
	if (compiled == nullptr)
	{
		return XR_ERROR_VALIDATION_FAILURE;
	}
	std::filesystem::path captureBase;
	if (!compiled->captures.empty())
	{
		if (!captureRoot.empty())
		{
			captureBase = std::filesystem::path(protocol::WideFromUtf8(captureRoot));
			if (captureBase.empty() || !captureBase.is_absolute())
			{
				error = "captureDirectory must be an absolute path";
				return XR_ERROR_VALIDATION_FAILURE;
			}
		}
		else
		{
			std::error_code tempError;
			captureBase = std::filesystem::temp_directory_path(tempError);
			if (tempError || captureBase.empty())
			{
				error = "temporary directory unavailable for captures";
				return XR_ERROR_RUNTIME_FAILURE;
			}
			captureBase = captureBase / L"AgentXR" / L"captures";
		}
	}
	std::lock_guard lock(mutex);
	if (!running || closing || (state != XR_SESSION_STATE_VISIBLE && state != XR_SESSION_STATE_FOCUSED))
	{
		error = "session must be running and visible";
		return XR_ERROR_SESSION_NOT_RUNNING;
	}
	if (pendingEpoch != nullptr)
	{
		error = "timeline already pending";
		return XR_ERROR_LIMIT_REACHED;
	}
	const bool hasOutstandingFrames = !waitedFrameIds.empty() || !begunFrameIds.empty();
	const bool activeRun = activeEpoch != nullptr && (report.status == "armed" || report.status == "running");
	if (nextTimelineId == 0 || nextTimelineId == std::numeric_limits<uint64_t>::max())
	{
		error = "timeline id exhausted";
		return XR_ERROR_LIMIT_REACHED;
	}
	PruneRetainedEpochs();
	const bool retainActive = activeEpoch != nullptr && timelineStart > 0;
	if (retainActive && retainedEpochs.size() >= 4)
	{
		error = "four unreleased timeline epochs retained";
		return XR_ERROR_LIMIT_REACHED;
	}
	compiled->id = nextTimelineId++;
	timelineId = compiled->id;
	if (!compiled->captures.empty())
	{
		// Unique per process, session generation, and timeline; the encode worker creates it on first write.
		const std::wstring runName = L"p" + std::to_wstring(GetCurrentProcessId()) + L"-g" + std::to_wstring(sessionGeneration) + L"-t" + std::to_wstring(timelineId);
		compiled->captureDirectory = captureBase / runName;
		if (compositor != nullptr)
		{
			compositor->ReserveCaptureBuffers(std::min<size_t>(compiled->captures.size(), 2));
		}
	}
	// Running or still-owned frames require activation at the next frame boundary.
	if (activeRun || hasOutstandingFrames)
	{
		pendingTimelineId = timelineId;
		pendingEpoch = std::move(compiled);
		return XR_SUCCESS;
	}
	if (activeEpoch != nullptr)
	{
		completedReports.emplace_back(activeEpoch->id, std::move(report));
		if (completedReports.size() > 4)
		{
			completedReports.pop_front();
		}
		if (retainActive)
		{
			retainedEpochs.push_back({timelineStart, frameId, activeEpoch});
		}
	}
	previousFallbackState.reset();
	activeEpoch = std::move(compiled);
	timelineStart = 0;
	canceledAt.reset();
	inputsNeutralized = false;
	neutralizePending = false;
	fallbackState = activeEpoch->samples.front().state;
	lastPublishedState = fallbackState;
	lastSyncTime = 0;
	report = NewReport(*activeEpoch, "armed");
	return XR_SUCCESS;
}

XrResult Session::CancelTimeline(uint64_t timelineId, std::string& error)
{
	std::lock_guard lock(mutex);
	if (pendingEpoch != nullptr && pendingTimelineId == timelineId)
	{
		pendingEpoch.reset();
		pendingTimelineId = 0;
		return XR_SUCCESS;
	}
	if (activeEpoch == nullptr || activeEpoch->id != timelineId)
	{
		error = "timeline not active";
		return XR_ERROR_HANDLE_INVALID;
	}
	if (canceledAt.has_value())
	{
		return XR_SUCCESS;
	}
	canceledAt = instance->clock.Now();
	neutralizePending = true;
	report.status = "canceled";
	report.error = "canceled by controller";
	return XR_SUCCESS;
}

void Session::NeutralizeInputs()
{
	std::lock_guard lock(mutex);
	neutralizePending = true;
	if (activeEpoch != nullptr && !canceledAt.has_value())
	{
		canceledAt = instance->clock.Now();
		report.status = "canceled";
		report.error = "controlling connection lost";
	}
}

protocol::Json Session::Snapshot() const
{
	std::lock_guard lock(mutex);
	Json result = {{"sessionState", static_cast<int>(state)}, {"running", running}, {"focused", IsFocused()}, {"sessionGeneration", sessionGeneration}, {"frameId", frameId}, {"frameWaited", frameWaited}, {"frameBegun", frameBegun}, {"graphics", {{"d3d12", device != nullptr}, {"adapterLuidLow", adapterLuid.LowPart}, {"adapterLuidHigh", adapterLuid.HighPart}, {"deviceLost", compositor != nullptr && compositor->DeviceLost()}}}, {"tracking", StateJson(lastPublishedState)}, {"frame", {{"submitted", submittedFrameId}, {"composed", composedFrameId}, {"presented", presentedFrameId}}}, {"timeline", {{"id", report.timelineId}, {"status", report.status}, {"start", report.authoredStart}, {"end", report.authoredEnd}, {"plannedSamples", report.plannedSamples}, {"appliedSamples", report.appliedSamples}, {"observedSamples", report.observedSamples}, {"unobservedDigitalTransitions", report.unobservedDigitalTransitions}}}};
	result["timeline"]["pendingId"] = pendingTimelineId;
	result["timeline"]["pending"] = pendingEpoch != nullptr;
	result["timeSeconds"] = static_cast<double>(instance->clock.Now()) / 1e9;
	// Frame-pipeline diagnostics: what keeps retained timeline epochs alive.
	Json retained = Json::array();
	for (const RetainedEpoch& epoch : retainedEpochs)
	{
		retained.push_back({{"timelineId", epoch.epoch != nullptr ? epoch.epoch->id : 0}, {"barrierFrameId", epoch.barrierFrameId}});
	}
	uint64_t oldestUnended = 0;
	for (const FrameRecord& frame : frames)
	{
		if (frame.begun && !frame.ended && !frame.discarded)
		{
			oldestUnended = frame.id;
			break;
		}
	}
	result["pipeline"] = {
		{"retainedEpochs", retained},
		{"waitedFrameIds", Json(std::vector<uint64_t>(waitedFrameIds.begin(), waitedFrameIds.end()))},
		{"begunFrameIds", Json(std::vector<uint64_t>(begunFrameIds.begin(), begunFrameIds.end()))},
		{"oldestUnendedBegunFrame", oldestUnended},
		{"newestEndedFrame", newestEndedFrameId},
		{"abandonedFrames", AbandonedFrameCountLocked()},
		{"reclaimedFrames", reclaimedFrames},
		{"frameRecords", frames.size()}};
	if (compositor != nullptr)
	{
		result["compositor"]["lastCompletedFrame"] = compositor->LastCompletedFrame();
	}
	return result;
}

RunReport* Session::FindReportLocked(uint64_t timelineId)
{
	if (timelineId == 0)
	{
		return nullptr;
	}
	if (report.timelineId == timelineId)
	{
		return &report;
	}
	for (auto& [id, completed] : completedReports)
	{
		if (id == timelineId)
		{
			return &completed;
		}
	}
	return nullptr;
}

RunReport Session::NewReport(const TimelineEpoch& epoch, const char* status)
{
	RunReport run;
	run.timelineId = epoch.id;
	run.status = status;
	run.plannedSamples = static_cast<uint32_t>(epoch.samples.size());
	run.framePeriod = 11111111;
	if (!epoch.captures.empty())
	{
		run.captureDirectory = protocol::Utf8FromWide(epoch.captureDirectory.wstring());
		for (const CapturePoint& point : epoch.captures)
		{
			ScheduledCaptureRecord record;
			record.index = point.index;
			record.label = point.label;
			record.requestedNs = point.offsetNs;
			run.captures.push_back(std::move(record));
		}
	}
	return run;
}

protocol::Json Session::ReportPage(uint64_t timelineId, size_t cursor, size_t limit, bool summary)
{
	std::lock_guard lock(mutex);
	if (limit == 0 || limit > 1000) limit = 1000;
	SettleScheduledCapturesLocked();
	if (pendingEpoch != nullptr && pendingTimelineId == timelineId)
	{
		const RunReport pendingReport = NewReport(*pendingEpoch, "armed");
		Json result = ReportJson(pendingReport, cursor, limit, summary);
		result.update(CapturesJsonLocked(pendingReport));
		return result;
	}
	if (const RunReport* found = FindReportLocked(timelineId))
	{
		Json result = ReportJson(*found, cursor, limit, summary);
		result.update(CapturesJsonLocked(*found));
		return result;
	}
	return {{"status", "report_expired"}, {"timelineId", timelineId}};
}

namespace
{
bool CaptureTerminal(const ScheduledCaptureRecord& record)
{
	return record.status == "written" || record.status == "failed" || record.status == "missed";
}

const FrameRecord* FindFrame(const std::vector<FrameRecord>& frames, uint64_t frameId)
{
	const auto found = std::lower_bound(frames.begin(), frames.end(), frameId, [](const FrameRecord& frame, uint64_t id) { return frame.id < id; });
	return found != frames.end() && found->id == frameId ? &*found : nullptr;
}
} // namespace

protocol::Json Session::TimelineStatus(uint64_t timelineId)
{
	// Cheap: no frame or action-sync serialization, so polling it does not stall the frame loop.
	std::lock_guard lock(mutex);
	SettleScheduledCapturesLocked();
	Json result = {{"timelineId", timelineId}, {"timeSeconds", static_cast<double>(instance->clock.Now()) / 1e9}, {"abandonedFrames", AbandonedFrameCountLocked()}, {"retainedEpochs", retainedEpochs.size()}};
	if (pendingEpoch != nullptr && pendingTimelineId == timelineId)
	{
		result["status"] = "armed";
		result["pending"] = true;
		result["capturesSettled"] = false;
		return result;
	}
	const RunReport* found = FindReportLocked(timelineId);
	if (found == nullptr)
	{
		result["status"] = "report_expired";
		return result;
	}
	result["status"] = found->status;
	result["error"] = found->error;
	result["pending"] = false;
	result["missedFrameCount"] = found->missedFrameCount;
	result["unobservedDigitalTransitions"] = found->unobservedDigitalTransitions;
	const bool terminal = found->status != "armed" && found->status != "running";
	bool settled = terminal;
	for (const ScheduledCaptureRecord& record : found->captures)
	{
		settled = settled && CaptureTerminal(record);
	}
	result["captureCount"] = found->captures.size();
	result["capturesSettled"] = settled;
	return result;
}

protocol::Json Session::CapturesPage(uint64_t timelineId)
{
	std::lock_guard lock(mutex);
	SettleScheduledCapturesLocked();
	if (pendingEpoch != nullptr && pendingTimelineId == timelineId)
	{
		const RunReport pendingReport = NewReport(*pendingEpoch, "armed");
		Json result = {{"timelineId", timelineId}, {"status", "armed"}};
		result.update(CapturesJsonLocked(pendingReport));
		return result;
	}
	if (const RunReport* found = FindReportLocked(timelineId))
	{
		Json result = {{"timelineId", timelineId}, {"status", found->status}, {"error", found->error}};
		result.update(CapturesJsonLocked(*found));
		return result;
	}
	return {{"status", "report_expired"}, {"timelineId", timelineId}};
}


void Session::SettleScheduledCapturesLocked()
{
	const auto settle = [this](RunReport& run)
	{
		if (run.captures.empty() || run.captureManifestQueued || run.status == "armed" || run.status == "running")
		{
			return;
		}
		if (std::none_of(run.captures.begin(), run.captures.end(), [](const ScheduledCaptureRecord& record) { return record.status == "pending"; }))
		{
			MaybeQueueCaptureManifestLocked(run);
			return;
		}
		const auto outstanding = [&](const std::deque<uint64_t>& ids)
		{
			for (uint64_t id : ids)
			{
				const FrameRecord* frame = FindFrame(frames, id);
				if (frame != nullptr && frame->timelineId == run.timelineId && !IsAbandonedFrameLocked(id))
				{
					return true;
				}
			}
			return false;
		};
		if (outstanding(waitedFrameIds) || outstanding(begunFrameIds))
		{
			return;
		}
		std::string reason = run.status == "completed" ? "timeline ended before a composited frame reached the capture time" : "timeline " + run.status + " before the capture time";
		if (run.status != "completed" && !run.error.empty())
		{
			reason += ": " + run.error;
		}
		for (ScheduledCaptureRecord& record : run.captures)
		{
			if (record.status == "pending")
			{
				record.status = "missed";
				record.error = reason;
			}
		}
		MaybeQueueCaptureManifestLocked(run);
	};
	settle(report);
	for (auto& [id, completed] : completedReports)
	{
		settle(completed);
	}
}

void Session::MaybeQueueCaptureManifestLocked(RunReport& run)
{
	if (run.captures.empty() || run.captureManifestQueued || run.captureDirectory.empty())
	{
		return;
	}
	for (const ScheduledCaptureRecord& record : run.captures)
	{
		if (!CaptureTerminal(record))
		{
			return;
		}
	}
	run.captureManifestQueued = true;
	const std::filesystem::path manifestPath = std::filesystem::path(protocol::WideFromUtf8(run.captureDirectory)) / L"captures.json";
	run.captureManifestPath = protocol::Utf8FromWide(manifestPath.wstring());
	if (compositor == nullptr)
	{
		return;
	}
	CaptureJob job;
	job.timelineId = run.timelineId;
	job.manifestPath = manifestPath;
	job.manifest = {{"timelineId", run.timelineId}, {"sessionGeneration", sessionGeneration}, {"status", run.status}};
	job.manifest.update(CapturesJsonLocked(run));
	compositor->QueueCaptureJob(std::move(job));
}

protocol::Json Session::CapturesJsonLocked(const RunReport& run) const
{
	Json captures = Json::array();
	uint32_t written = 0, failed = 0, missed = 0, pending = 0, lateFollowing = 0;
	for (const ScheduledCaptureRecord& record : run.captures)
	{
		Json item = {{"index", record.index}, {"label", record.label}, {"status", record.status}, {"requestedTimeSeconds", static_cast<double>(record.requestedNs) / 1e9}, {"requestedOffsetNs", record.requestedNs}};
		if (!record.error.empty()) item["error"] = record.error;
		if (record.frameId != 0)
		{
			item["frameId"] = record.frameId;
			item["displayTime"] = record.displayTime;
			item["timelineTimeNs"] = record.timelineNs;
			item["timelineTimeSeconds"] = static_cast<double>(record.timelineNs) / 1e9;
			item["delayMs"] = static_cast<double>(record.timelineNs - record.requestedNs) / 1e6;
			item["frameLate"] = record.frameLate;
			item["frameMissedPeriods"] = record.frameMissedPeriods;
			item["composeMicros"] = record.composeMicros;
		}
		if (record.captureTimestamp != 0) item["captureTimestamp"] = record.captureTimestamp;
		if (!record.path.empty())
		{
			item["path"] = record.path;
			item["metadataPath"] = record.metadataPath;
		}
		if (record.status == "written")
		{
			item["binaryLength"] = record.binaryLength;
			item["encodeMicros"] = record.encodeMicros;
		}
		if (record.followingFrameId != 0)
		{
			const FrameRecord* following = FindFrame(frames, record.followingFrameId);
			if (following != nullptr)
			{
				item["followingFrame"] = {{"frameId", following->id}, {"late", following->late}, {"missedPeriods", following->missedPeriods}};
				// late is set by any wake-up overshoot; a whole missed display period is what shows a capture delayed pacing.
				if (following->missedPeriods != 0) ++lateFollowing;
			}
			else
			{
				item["followingFrame"] = {{"frameId", record.followingFrameId}, {"late", nullptr}, {"missedPeriods", nullptr}};
			}
		}
		if (record.status == "written") ++written;
		else if (record.status == "failed") ++failed;
		else if (record.status == "missed") ++missed;
		else ++pending;
		captures.push_back(std::move(item));
	}
	Json result = {{"captures", std::move(captures)}};
	if (!run.captures.empty())
	{
		result["captureDirectory"] = run.captureDirectory;
		result["captureSummary"] = {{"total", run.captures.size()}, {"written", written}, {"failed", failed}, {"missed", missed}, {"inProgress", pending}, {"followingFramesWithMissedPeriods", lateFollowing}, {"settled", pending == 0}};
		if (!run.captureManifestPath.empty()) result["captureManifest"] = run.captureManifestPath;
	}
	return result;
}

void Session::CompleteScheduledCapture(uint64_t timelineId, const std::vector<uint32_t>& indices, bool written, const std::string& error, uint64_t binaryLength, int64_t encodeMicros)
{
	std::lock_guard lock(mutex);
	RunReport* run = FindReportLocked(timelineId);
	if (run == nullptr)
	{
		return;
	}
	for (uint32_t index : indices)
	{
		if (index >= run->captures.size()) continue;
		ScheduledCaptureRecord& record = run->captures[index];
		record.status = written ? "written" : "failed";
		record.error = written ? std::string{} : error;
		record.binaryLength = written ? binaryLength : 0;
		record.encodeMicros = encodeMicros;
	}
	MaybeQueueCaptureManifestLocked(*run);
}

XrResult Session::Capture(uint64_t afterFrameId, Json& metadata, std::vector<uint8_t>& png, uint32_t timeoutMs)
{
	using Clock = std::chrono::steady_clock;
	std::unique_lock lock(mutex);
	const bool unbounded = timeoutMs == UINT32_MAX;
	const auto startedAt = Clock::now();
	Clock::time_point deadline = Clock::time_point::max();
	if (!unbounded)
	{
		const auto timeout = std::chrono::milliseconds(timeoutMs);
		const auto maxDelay = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::time_point::max() - startedAt);
		if (timeout < maxDelay)
		{
			deadline = startedAt + std::chrono::duration_cast<Clock::duration>(timeout);
		}
	}
	while (true)
	{
		if (compositor == nullptr || compositor->DeviceLost())
		{
			return XR_ERROR_GRAPHICS_DEVICE_INVALID;
		}
		uint32_t remainingMs = UINT32_MAX;
		if (!unbounded)
		{
			if (timeoutMs == 0)
			{
				remainingMs = 0;
			}
			else
			{
				const auto remaining = deadline - Clock::now();
				if (remaining <= Clock::duration::zero())
				{
					return XR_TIMEOUT_EXPIRED;
				}
				auto remainingMsDuration = std::chrono::duration_cast<std::chrono::milliseconds>(remaining);
				if (std::chrono::duration_cast<Clock::duration>(remainingMsDuration) < remaining)
				{
					remainingMsDuration += std::chrono::milliseconds(1);
				}
				const auto maxFiniteWait = std::chrono::milliseconds(UINT32_MAX - 1);
				if (remainingMsDuration > maxFiniteWait)
				{
					remainingMsDuration = maxFiniteWait;
				}
				remainingMs = static_cast<uint32_t>(remainingMsDuration.count());
			}
		}
		const XrResult result = compositor->Capture(afterFrameId, metadata, png, remainingMs);
		if (result != XR_TIMEOUT_EXPIRED)
		{
			return result;
		}
		if (timeoutMs == 0)
		{
			return XR_TIMEOUT_EXPIRED;
		}
		if (unbounded)
		{
			captureCv.wait(lock);
			continue;
		}
		if (Clock::now() >= deadline)
		{
			return XR_TIMEOUT_EXPIRED;
		}
		captureCv.wait_until(lock, deadline);
		if (Clock::now() >= deadline)
		{
			return XR_TIMEOUT_EXPIRED;
		}
	}
}

void Session::InvalidateChildren()
{
	for (XrSpace handle : spaces)
	{
		if (handle != XR_NULL_HANDLE && handle->object != nullptr)
		{
			handle->alive = false;
			delete handle->object;
			handle->object = nullptr;
		}
	}
	spaces.clear();
	for (XrSwapchain handle : swapchains)
	{
		if (handle != XR_NULL_HANDLE && handle->object != nullptr)
		{
			handle->alive = false;
			delete handle->object;
			handle->object = nullptr;
		}
	}
	swapchains.clear();
	for (XrHandTrackerEXT handle : handTrackers)
	{
		if (handle != XR_NULL_HANDLE && handle->object != nullptr)
		{
			handle->alive = false;
			delete handle->object;
			handle->object = nullptr;
		}
	}
	handTrackers.clear();
	actionSets.clear();
}

} // namespace agentxr
