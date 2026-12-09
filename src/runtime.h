#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define XR_USE_GRAPHICS_API_D3D12 1
#define XR_NO_PROTOTYPES 1
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wincodec.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>
#include <wrl.h>

#include <functional>

 
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "protocol.h"

namespace agentxr
{
class ControlServer;
class Compositor;
struct Instance;
struct Session;
struct Space;
struct ActionSet;
struct Action;
struct Swapchain;
struct HandTracker;
struct TimelineEpoch;

inline constexpr uint64_t kInstanceMagic = 0x415852494E535441ULL;
inline constexpr uint64_t kSessionMagic = 0x415852534553534FULL;
inline constexpr uint64_t kSpaceMagic = 0x4158525350414345ULL;
inline constexpr uint64_t kActionSetMagic = 0x4158524153545345ULL;
inline constexpr uint64_t kActionMagic = 0x415852414354494FULL;
inline constexpr uint64_t kSwapchainMagic = 0x4158525357415043ULL;
inline constexpr uint64_t kHandTrackerMagic = 0x41585248414E4454ULL;
inline constexpr size_t kMaxOutstandingFrames = 1024;
// A frame still waited or begun this many frame ids behind the newest ended frame was abandoned by the application
// (for example two xrWaitFrame calls before one xrBeginFrame). It no longer pins retained timeline epochs or capture settling.
inline constexpr uint64_t kAbandonedFrameDepth = 8;

struct Vec3
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
};

struct Quat
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
	float w = 1.0f;
};

struct TrackedPose
{
	Vec3 position;
	Quat orientation;
	bool positionValid = true;
	bool orientationValid = true;
	bool positionTracked = true;
	bool orientationTracked = true;
};

struct ControllerState
{
	bool active = true;
	std::array<bool, 8> buttons{};
	std::array<bool, 16> touches{};
	float trigger = 0.0f;
	float squeeze = 0.0f;
	XrVector2f thumbstick{0.0f, 0.0f};
};

struct SimState
{
	bool focused = true;
	TrackedPose head;
	TrackedPose leftGrip;
	TrackedPose rightGrip;
	ControllerState left;
	ControllerState right;
};

SimState DefaultSimState();
bool IsLocalSpaceAnchoredToStage();
XrPosef ToXrPose(const TrackedPose& pose);
TrackedPose FromXrPose(const XrPosef& pose);

enum class Interpolation : uint8_t
{
	Step,
	Linear,
	EaseIn,
	EaseOut,
	EaseInOut
};

// Rigid, device-specific poses of the aim and palm spaces expressed in the grip space.
// Measured from a physical runtime by the calibration tool; see LoadDeviceProfile.
struct HandProfile
{
	XrPosef aimFromGrip;
	XrPosef palmFromGrip;
};

struct DeviceProfile
{
	HandProfile left;
	HandProfile right;
};

// Reads profiles/oculus-touch-controller.json next to the runtime DLL. On failure logs the expected path and the calibration command and returns false.
bool LoadDeviceProfile();
DeviceProfile GetDeviceProfile();

struct DiscreteChange
{
	int64_t offsetNs = 0;
	bool left = false;
	uint8_t channel = 0;
	bool oldValue = false;
	bool newValue = false;
};

struct TimelineSample
{
	int64_t offsetNs = 0;
	Interpolation interpolation = Interpolation::Linear;
	SimState state;
};

// A capture the timeline schedules for itself: taken on the first composited frame whose display time reaches offsetNs.
struct CapturePoint
{
	uint32_t index = 0;
	int64_t offsetNs = 0;
	std::string label;
};

inline constexpr size_t kMaxCapturePoints = 64;
inline constexpr size_t kMaxCaptureBuffers = 8;

struct TimelineEpoch
{
	uint64_t id = 0;
	int64_t durationNs = 0;
	// Authored waypoints. Each sample's interpolation shapes the segment that ends at it.
	std::vector<TimelineSample> samples;
	std::vector<DiscreteChange> digitalChanges;
	// Authored order; offsets need not be sorted.
	std::vector<CapturePoint> captures;
	std::filesystem::path captureDirectory;
};

// Lifecycle: pending -> capturing (GPU copy recorded) -> encoding (PNG queued) -> written | failed; pending -> missed when the run ends first.
struct ScheduledCaptureRecord
{
	uint32_t index = 0;
	std::string label;
	int64_t requestedNs = 0;
	std::string status = "pending";
	std::string error;
	uint64_t frameId = 0;
	XrTime displayTime = 0;
	int64_t timelineNs = 0;
	bool frameLate = false;
	uint32_t frameMissedPeriods = 0;
	// First frame waited after the capture copy; its late flag shows whether the copy delayed frame pacing.
	uint64_t followingFrameId = 0;
	int64_t composeMicros = 0;
	int64_t encodeMicros = 0;
	XrTime captureTimestamp = 0;
	uint64_t binaryLength = 0;
	std::string path;
	std::string metadataPath;
};

struct RetainedEpoch
{
	XrTime startTime = 0;
	uint64_t barrierFrameId = 0;
	std::shared_ptr<const TimelineEpoch> epoch;
};

struct FrameRecord
{
	uint64_t id = 0;
	uint64_t timelineId = 0;
	XrTime timelineStart = 0;
	XrTime displayTime = 0;
	XrDuration period = 0;
	uint32_t layerCount = 0;
	bool waited = false;
	bool begun = false;
	bool ended = false;
	bool discarded = false;
	bool late = false;
	bool focused = true;
	uint32_t missedPeriods = 0;
	bool composed = false;
	int32_t composeResult = static_cast<int32_t>(XR_SUCCESS);
	bool presentAttempted = false;
	bool presented = false;
	bool presentOccluded = false;
	bool presentStillDrawing = false;
	int32_t presentResult = 0;
	uint32_t authoredSamples = 0;
	uint32_t appliedSamples = 0;
	uint32_t observedSamples = 0;
};


struct ActionSyncRecord
{
	XrTime time = 0;
	bool focused = true;
	XrResult result = XR_SUCCESS;
	bool leftActive = true;
	bool rightActive = true;
	float leftTrigger = 0.0f;
	float rightTrigger = 0.0f;
	float leftSqueeze = 0.0f;
	float rightSqueeze = 0.0f;
	XrVector2f leftThumbstick{0.0f, 0.0f};
	XrVector2f rightThumbstick{0.0f, 0.0f};
	std::array<bool, 8> leftButtons{};
	std::array<bool, 8> rightButtons{};
	uint32_t observedSamples = 0;
	uint32_t unobservedDigitalTransitions = 0;
};

struct HapticRecord
{
	XrTime time = 0;
	bool left = false;
	float amplitude = 0.0f;
	float frequency = 0.0f;
	XrDuration duration = 0;
	bool stopped = false;
};

struct RunReport
{
	uint64_t timelineId = 0;
	std::string status = "idle";
	std::string error;
	XrTime authoredStart = 0;
	XrTime authoredEnd = 0;
	XrTime actualFirstFrame = 0;
	XrTime actualLastFrame = 0;
	XrDuration framePeriod = 0;
	XrDuration maxFrameGap = 0;
	uint32_t plannedSamples = 0;
	uint32_t appliedSamples = 0;
	uint32_t observedSamples = 0;
	uint32_t unobservedDigitalTransitions = 0;
	uint32_t lateSampleCount = 0;
	uint32_t missedFrameCount = 0;
	uint32_t validityTransitions = 0;
	uint32_t trackingTransitions = 0;
	uint32_t focusTransitions = 0;
	bool overflow = false;
	bool undersampled = false;
	uint64_t submittedFrameId = 0;
	uint64_t composedFrameId = 0;
	uint64_t presentedFrameId = 0;
	std::vector<FrameRecord> frames;
	std::vector<ActionSyncRecord> actionSyncs;
	std::vector<HapticRecord> haptics;
	std::string captureDirectory;
	std::vector<ScheduledCaptureRecord> captures;
	bool captureManifestQueued = false;
	std::string captureManifestPath;
};

struct Clock
{
	int64_t qpcFrequency = 0;
	int64_t qpcOrigin = 0;
	mutable std::atomic<XrTime> lastTime{0};

	Clock() = default;
	Clock(const Clock& other)
		: qpcFrequency(other.qpcFrequency)
		, qpcOrigin(other.qpcOrigin)
		, lastTime(other.lastTime.load(std::memory_order_relaxed))
	{
	}
	Clock& operator=(const Clock& other)
	{
		qpcFrequency = other.qpcFrequency;
		qpcOrigin = other.qpcOrigin;
		lastTime.store(other.lastTime.load(std::memory_order_relaxed), std::memory_order_relaxed);
		return *this;
	}

	static Clock Create();
	XrTime Now() const;
	XrTime FromQpc(int64_t qpc) const;
	int64_t ToQpc(XrTime time) const;
	bool SleepUntilQpc(int64_t targetQpc) const;
};

enum class SpaceKind : uint8_t
{
	View,
	Local,
	Stage,
	LocalFloor,
	Action
};

enum class InputKind : uint8_t
{
	Button,
	Proximity,
	Touch,
	Trigger,
	Squeeze,
	Thumbstick,
	ThumbstickX,
	ThumbstickY,
	Pose,
	Haptic
};

struct InputRef
{
	bool left = false;
	InputKind kind = InputKind::Button;
	uint8_t channel = 0;
};

struct Binding
{
	XrPath path = XR_NULL_PATH;
	XrPath subactionPath = XR_NULL_PATH;
	InputRef input;
};

struct ActionSnapshot
{
	bool active = false;
	bool changed = false;
	XrTime lastChangeTime = 0;
	bool booleanValue = false;
	float floatValue = 0.0f;
	XrVector2f vectorValue{0.0f, 0.0f};
};

struct Instance
{
	XrInstance_T* handle = nullptr;
	Clock clock;
	std::atomic<bool> closing{false};
	bool d3d12Enabled = false;
	std::atomic<bool> graphicsRequirementsQueried{false};
	// Core 1.1 (or XR_EXT_local_floor on a 1.0 instance) exposes LOCAL_FLOOR.
	bool localFloorEnabled = false;
	// True when the application created the instance with apiVersion 1.1.
	bool version11 = false;
	bool compositionLayerDepthEnabled = false;
	bool palmPoseEnabled = false;
	bool activeActionSetPriorityEnabled = false;
	bool handTrackingEnabled = false;
	bool eyeGazeEnabled = false;
	bool locateSpacesEnabled = false;
	bool maintenance1Enabled = false;
	XrSystemId systemId = 1;
	std::string instanceId;
	std::filesystem::path manifestPath;
	uint64_t processCreationTime = 0;
	mutable std::mutex mutex;
	std::mutex eventMutex;
	std::deque<std::vector<uint8_t>> events;
	uint32_t lostEventCount = 0;
	std::vector<XrSession> sessions;
	std::vector<XrActionSet> actionSets;
	std::unordered_map<std::string, XrPath> paths;
	std::unordered_map<XrPath, std::string> pathStrings;
	XrPath nextPath = 1;
	std::unordered_map<XrPath, std::vector<std::pair<XrAction, XrPath>>> suggestions;
	std::unique_ptr<ControlServer> control;
	std::atomic<uint64_t> generationCounter{0};
	std::atomic<uint64_t> nextConnection{1};
	std::mutex leaseMutex;
	uint64_t controllerLease = 0;

	XrPath InternPath(std::string_view path);
	std::string PathString(XrPath path) const;
	bool IsPath(XrPath path, std::string_view expected) const;
	void QueueEvent(const XrEventDataBaseHeader* eventData, size_t size);
	bool PopEvent(XrEventDataBuffer& eventData);
	XrResult HandleControl(uint64_t connectionId, const protocol::Json& request, protocol::PipeFrame& response);
	bool AcquireLease(uint64_t connectionId);
	// Pipe disconnects release the mutation lease; explicit teardown callers request cancellation.
	void ReleaseLease(uint64_t connectionId, bool cancelRun);
	void InvalidateChildren();
};

struct Session
{
	XrSession_T* handle = nullptr;
	Instance* instance = nullptr;
	mutable std::mutex mutex;
	std::condition_variable captureCv;
	XrSessionState state = XR_SESSION_STATE_IDLE;
	XrViewConfigurationType viewConfiguration = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
	bool running = false;
	bool frameWaited = false;
	bool frameBegun = false;
	uint64_t waitedFrameId = 0;
	uint64_t begunFrameId = 0;
	std::deque<uint64_t> waitedFrameIds;
	std::deque<uint64_t> begunFrameIds;
	std::mutex frameEndMutex;
	bool actionSetsAttached = false;
	bool closing = false;
	bool requestExit = false;
	XrTime frameEpochStartTime = 0;
	XrTime nextDisplayTime = 0;
	int64_t nextDeadlineQpc = 0;
	uint64_t frameId = 0;
	uint64_t submittedFrameId = 0;
	uint64_t composedFrameId = 0;
	uint64_t presentedFrameId = 0;
	uint64_t newestEndedFrameId = 0;
	uint64_t reclaimedFrames = 0;
	uint64_t nextTimelineId = 1;
	uint64_t sessionGeneration = 0;
	XrTime lastSyncTime = 0;
	bool lastSyncFocused = false;
	XrPosef localOrigin{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
	XrPosef localFloorOrigin{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
	XrPosef stageOrigin{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
	bool inputsNeutralized = false;
	bool neutralizePending = false;
	SimState fallbackState = DefaultSimState();
	SimState lastPublishedState = DefaultSimState();
	std::optional<SimState> previousFallbackState;
	RunReport report;
	std::shared_ptr<const TimelineEpoch> activeEpoch;
	XrTime timelineStart = 0;
	std::shared_ptr<const TimelineEpoch> pendingEpoch;
	uint64_t pendingTimelineId = 0;
	std::deque<RetainedEpoch> retainedEpochs;
	std::deque<std::pair<uint64_t, RunReport>> completedReports;
	std::optional<XrTime> canceledAt;
	std::vector<FrameRecord> frames;
	std::vector<XrSpace> spaces;
	std::vector<XrActionSet> actionSets;
	std::vector<XrSwapchain> swapchains;
	std::vector<XrHandTrackerEXT> handTrackers;
	Compositor* compositor = nullptr;
	ID3D12Device* device = nullptr;
	ID3D12CommandQueue* queue = nullptr;
	LUID adapterLuid{};

	bool IsFocused() const;
	void RefreshFrameAliases();
	void QueueState(XrSessionState newState);
	XrTime ValidateTime(XrTime time) const;
	SimState StateAt(XrTime time, std::shared_ptr<const TimelineEpoch>* epoch = nullptr) const;
	SimState StateAtLocked(XrTime time, std::shared_ptr<const TimelineEpoch>* epoch = nullptr) const;
	// captureRoot: absolute UTF-8 directory for scheduled captures, or empty for %TEMP%/AgentXR/captures.
	XrResult SubmitTimeline(const protocol::Json& timeline, const std::string& captureRoot, uint64_t& timelineId, std::string& error);
	bool ActivatePendingTimeline(XrTime startTime);
	void PruneRetainedEpochs();
	bool IsAbandonedFrameLocked(uint64_t id) const;
	// Called from xrWaitFrame only: drops abandoned ids still queued as waited (never begun ones, which an
	// in-flight xrEndFrame may still displace) and marks their records discarded.
	void ReclaimAbandonedWaitedFramesLocked();
	uint32_t AbandonedFrameCountLocked() const;
	protocol::Json TimelineStatus(uint64_t timelineId);
	XrResult CancelTimeline(uint64_t timelineId, std::string& error);
	protocol::Json Snapshot() const;
	protocol::Json ReportPage(uint64_t timelineId, size_t cursor, size_t limit, bool summary = false);
	protocol::Json CapturesPage(uint64_t timelineId);
	RunReport* FindReportLocked(uint64_t timelineId);
	static RunReport NewReport(const TimelineEpoch& epoch, const char* status);
	// Marks pending capture points of finished runs as missed once no frame of that run is outstanding.
	void SettleScheduledCapturesLocked();
	void MaybeQueueCaptureManifestLocked(RunReport& run);
	protocol::Json CapturesJsonLocked(const RunReport& run) const;
	// Called by the compositor's encode worker after it wrote (or failed to write) the PNGs of one capture frame.
	void CompleteScheduledCapture(uint64_t timelineId, const std::vector<uint32_t>& indices, bool written, const std::string& error, uint64_t binaryLength, int64_t encodeMicros);
	XrResult Capture(uint64_t afterFrameId, protocol::Json& metadata, std::vector<uint8_t>& png, uint32_t timeoutMs);
	void NeutralizeInputs();
	void InvalidateChildren();
};

struct Space
{
	XrSpace_T* handle = nullptr;
	Session* session = nullptr;
	SpaceKind kind = SpaceKind::Local;
	XrReferenceSpaceType referenceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
	XrPosef poseInParent{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
	XrAction action = XR_NULL_HANDLE;
	XrPath subactionPath = XR_NULL_PATH;
};

struct HandTracker
{
	XrHandTrackerEXT_T* handle = nullptr;
	Session* session = nullptr;
	XrHandEXT hand = XR_HAND_LEFT_EXT;
};

// Pose of `space` in `base` at `time`, with the velocity of that relative pose.
// velocityFlags stay zero unless withVelocity is set and the pose was valid at time and time +/- 0.5 ms.
struct RelativeMotion
{
	XrSpaceLocationFlags locationFlags = 0;
	XrPosef pose{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
	XrSpaceVelocityFlags velocityFlags = 0;
	XrVector3f linearVelocity{0.0f, 0.0f, 0.0f};
	XrVector3f angularVelocity{0.0f, 0.0f, 0.0f};
};

// Returns XR_ERROR_TIME_INVALID for an unlocatable time; handles must already be validated and share a session.
XrResult LocateRelative(Space& space, Space& base, XrTime time, bool withVelocity, RelativeMotion& motion);

// The single path -> tracking-origin pose resolver. Handles /user/head and /user/hand/{left,right}/input/{grip,aim,palm_ext,grip_surface}/pose.
// Aim and palm poses are grip composed with the device profile. Unknown paths and inactive controllers yield an untracked, invalid pose.
TrackedPose ResolveInputPose(const SimState& state, std::string_view path);

struct ActionSet
{
	XrActionSet_T* handle = nullptr;
	Instance* instance = nullptr;
	std::string name;
	std::string localizedName;
	uint32_t priority = 0;
	bool destroyed = false;
	bool everAttached = false;
	std::vector<XrAction> actions;
};

struct Action
{
	XrAction_T* handle = nullptr;
	ActionSet* actionSet = nullptr;
	Instance* instance = nullptr;
	std::string name;
	std::string localizedName;
	XrActionType type = XR_ACTION_TYPE_BOOLEAN_INPUT;
	std::vector<XrPath> subactionPaths;
	std::vector<Binding> bindings;
	std::unordered_map<XrPath, ActionSnapshot> snapshots;
	ActionSnapshot aggregate;
	bool destroyed = false;
};

struct SwapchainImage
{
	Microsoft::WRL::ComPtr<ID3D12Resource> resource;
	uint64_t fenceValue = 0;
	uint64_t releaseSerial = 0;
	uint64_t lastComposedReleaseSerial = 0;
	bool acquired = false;
	bool waited = false;
	bool released = false;
	D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
};

struct Swapchain
{
	XrSwapchain_T* handle = nullptr;
	Session* session = nullptr;
	XrSwapchainCreateInfo info{};
	DXGI_FORMAT resourceFormat = DXGI_FORMAT_UNKNOWN;
	DXGI_FORMAT viewFormat = DXGI_FORMAT_UNKNOWN;
	std::vector<SwapchainImage> images;
	uint32_t nextIndex = 0;
	std::deque<uint32_t> acquiredIndices;
	std::deque<uint32_t> waitedIndices;
	uint32_t lastReleasedIndex = UINT32_MAX;
	bool staticImage = false;
	bool depth = false;
	bool destroyed = false;
};

struct CompositionResult
{
	bool composed = false;
	bool presentAttempted = false;
	int32_t presentResult = 0;
	// Set when Compose was asked for a scheduled capture and copied the composited output into this readback buffer.
	Microsoft::WRL::ComPtr<ID3D12Resource> captureBuffer;
	std::string captureError;
};

struct CaptureTarget
{
	uint32_t index = 0;
	std::filesystem::path pngPath;
	std::filesystem::path metadataPath;
	protocol::Json metadata;
};

// One unit of work for the compositor's encode worker: encode a readback buffer to PNG files, or write a manifest.
struct CaptureJob
{
	uint64_t timelineId = 0;
	Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
	std::vector<CaptureTarget> targets;
	std::filesystem::path manifestPath;
	protocol::Json manifest;
};

// Same frame metadata the capture action returns, without binaryLength.
protocol::Json CaptureFrameMetadata(const FrameRecord& frame, uint64_t sessionGeneration, XrTime captureTimestamp);

class Compositor
{
public:
	explicit Compositor(Session& session);
	~Compositor();
	bool Initialize(ID3D12Device* device, ID3D12CommandQueue* queue);
	bool StartPresentation();
	void StopPresentation();
	void Shutdown();
	XrResult CreateSwapchain(const XrSwapchainCreateInfo& info, Swapchain& swapchain);
	XrResult EnumerateSwapchainImages(Swapchain& swapchain, uint32_t capacity, uint32_t* count, XrSwapchainImageBaseHeader* images);
	XrResult AcquireSwapchainImage(Swapchain& swapchain, uint32_t* index);
	XrResult WaitSwapchainImage(Swapchain& swapchain, XrDuration timeout);
	XrResult ReleaseSwapchainImage(Swapchain& swapchain);
	bool PrepareSwapchainDestroy(Swapchain& swapchain, bool forceReset);
	XrResult Compose(const XrFrameEndInfo& endInfo, uint64_t frameId, CompositionResult& result, bool captureRequested = false);
	XrResult Capture(uint64_t afterFrameId, protocol::Json& metadata, std::vector<uint8_t>& png, uint32_t timeoutMs);
	// Preallocates readback buffers so the first scheduled captures do not allocate during a frame.
	void ReserveCaptureBuffers(size_t count);
	// False when no worker can take the job; the caller reports the capture as failed.
	bool QueueCaptureJob(CaptureJob job);
	void ReleaseCaptureBuffer(Microsoft::WRL::ComPtr<ID3D12Resource> buffer);
	uint64_t LastCompletedFrame() const;
	uint64_t LastPresentedFrame() const;
	bool DeviceLost() const;
	void MarkPresentationWindowClosed() noexcept;

private:
	Session& session;
	std::atomic<HWND> hostWindow{nullptr};
	HWND window = nullptr;
	Microsoft::WRL::ComPtr<ID3D12Device> device;
	Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
	Microsoft::WRL::ComPtr<ID3D12Fence> fence;
	Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
	Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commandList;
	Microsoft::WRL::ComPtr<IDXGISwapChain3> windowSwapchain;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtvHeap;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> srvHeap;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> rootSignature;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline;
	Microsoft::WRL::ComPtr<ID3D12Resource> constantBuffer;
	uint8_t* constantData = nullptr;
	Microsoft::WRL::ComPtr<ID3D12Resource> windowBuffers[2];
	UINT windowBufferCount = 0;
	Microsoft::WRL::ComPtr<ID3D12Resource> output;
	Microsoft::WRL::ComPtr<ID3D12Resource> readback;
	UINT readbackRowPitch = 0;
	UINT readbackHeight = 0;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> windowRtvHeap;
	HANDLE fenceEvent = nullptr;
	UINT rtvStride = 0;
	UINT srvStride = 0;
	D3D12_RESOURCE_STATES outputState = D3D12_RESOURCE_STATE_RENDER_TARGET;
	uint64_t nextFence = 1;
	uint64_t completedFrame = 0;
	uint64_t presentedFrame = 0;
	uint64_t completedFence = 0;
	bool initialized = false;
	bool deviceLost = false;
	std::atomic<bool> presentationWindowClosed{false};
	enum class HostCommand : uint8_t
	{
		None,
		Create,
		Show,
		Destroy,
		Shutdown
	};
	std::thread hostThread;
	HANDLE hostWakeEvent = nullptr;
	std::mutex hostMutex;
	std::condition_variable hostCommandCv;
	HostCommand hostPendingCommand = HostCommand::None;
	uint64_t hostNextSerial = 0;
	uint64_t hostCompletedSerial = 0;
	bool hostCommandResult = false;
	std::wstring hostClassName;
	std::wstring hostTitle;
	std::atomic<bool> hostExited{true};
	std::atomic<uint64_t> lastComposeTick{0};
	mutable std::mutex mutex;
	// Scheduled-capture readback pool and encode worker. Lock order: session mutex, then compositor mutex, then captureMutex.
	// The worker never holds captureMutex while it takes the session mutex.
	std::mutex captureMutex;
	std::condition_variable captureCv;
	std::deque<CaptureJob> captureQueue;
	std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> freeCaptureBuffers;
	size_t captureBuffersOutstanding = 0;
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT captureFootprint{};
	UINT captureRows = 0;
	UINT64 captureBufferSize = 0;
	bool captureStopping = false;
	bool captureWorkerRunning = false;
	std::thread captureThread;

	bool CreateWindowResources();
	void DestroyPresentationLocked(bool windowAlreadyClosed = false);
	bool ConsumePresentationWindowClosed() noexcept;
	bool StartWindowHost();
	void WindowHostLoop();
	bool SendWindowHostCommand(HostCommand command, std::wstring_view className = {}, std::wstring_view title = {});
	void StopWindowHost();
	bool CreatePipeline();
	bool WaitFence(uint64_t value, uint32_t timeoutMs);
	bool SubmitAndSignal(uint64_t frameId);
	bool EncodePng(std::vector<uint8_t>& png);
	bool CreateCaptureBufferLocked(Microsoft::WRL::ComPtr<ID3D12Resource>& buffer);
	bool AcquireCaptureBufferLocked(Microsoft::WRL::ComPtr<ID3D12Resource>& buffer, std::string& error);
	void CaptureWorkerLoop();
	void RunCaptureJob(CaptureJob& job);
	void StopCaptureWorker();
};

class ControlServer
{
public:
	explicit ControlServer(Instance& instance);
	~ControlServer();
	bool Start();
	void Stop();
	std::wstring PipePath() const;

private:
	Instance& instance;
	std::wstring pipePath;
	std::atomic<bool> stopping{false};
	HANDLE listenThread = nullptr;
	HANDLE listenPipe = nullptr;
	std::mutex listenerMutex;
	std::mutex workersMutex;
	std::vector<HANDLE> workers;
	void ListenLoop();
	static DWORD WINAPI ListenThunk(void* context);
	static DWORD WINAPI ClientThunk(void* context);
	void ClientLoop(HANDLE pipe, uint64_t connectionId);
};

bool IsFinitePose(const XrPosef& pose);
bool IsAbsolutePath(std::string_view path);
bool IsValidInstance(XrInstance handle);
bool IsValidSession(XrSession handle);
bool IsValidSpace(XrSpace handle);
bool IsValidActionSet(XrActionSet handle);
bool IsValidAction(XrAction handle);
bool IsValidSwapchain(XrSwapchain handle);
bool IsValidHandTracker(XrHandTrackerEXT handle);
XrResult CheckType(const void* structure, XrStructureType expected);
XrResult CheckOutput(void* structure, XrStructureType expected);
XrResult EnumerateArray(uint32_t capacity, uint32_t* count, void* values, size_t elementSize, const void* source, uint32_t sourceCount);

XrResult GuardResult(const std::function<XrResult()>& callback) noexcept;

} // namespace agentxr

struct XrInstance_T
{
	uint64_t magic = agentxr::kInstanceMagic;
	agentxr::Instance* object = nullptr;
	bool alive = true;
};

struct XrSession_T
{
	uint64_t magic = agentxr::kSessionMagic;
	agentxr::Session* object = nullptr;
	bool alive = true;
};

struct XrSpace_T
{
	uint64_t magic = agentxr::kSpaceMagic;
	agentxr::Space* object = nullptr;
	bool alive = true;
};

struct XrActionSet_T
{
	uint64_t magic = agentxr::kActionSetMagic;
	agentxr::ActionSet* object = nullptr;
	bool alive = true;
};

struct XrAction_T
{
	uint64_t magic = agentxr::kActionMagic;
	agentxr::Action* object = nullptr;
	bool alive = true;
};

struct XrSwapchain_T
{
	uint64_t magic = agentxr::kSwapchainMagic;
	agentxr::Swapchain* object = nullptr;
	bool alive = true;
};

struct XrHandTrackerEXT_T
{
	uint64_t magic = agentxr::kHandTrackerMagic;
	agentxr::HandTracker* object = nullptr;
	bool alive = true;
};

#define AGENTXR_API __declspec(dllexport)

extern "C"
{
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrGetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrEnumerateApiLayerProperties(uint32_t capacity, uint32_t* count, XrApiLayerProperties* properties);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrEnumerateInstanceExtensionProperties(const char* layerName, uint32_t capacity, uint32_t* count, XrExtensionProperties* properties);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrCreateInstance(const XrInstanceCreateInfo* createInfo, XrInstance* instance);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrDestroyInstance(XrInstance instance);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrGetInstanceProperties(XrInstance instance, XrInstanceProperties* properties);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrPollEvent(XrInstance instance, XrEventDataBuffer* eventData);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrResultToString(XrInstance instance, XrResult value, char buffer[XR_MAX_RESULT_STRING_SIZE]);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrStructureTypeToString(XrInstance instance, XrStructureType value, char buffer[XR_MAX_STRUCTURE_NAME_SIZE]);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrGetSystem(XrInstance instance, const XrSystemGetInfo* getInfo, XrSystemId* systemId);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrGetSystemProperties(XrInstance instance, XrSystemId systemId, XrSystemProperties* properties);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrEnumerateEnvironmentBlendModes(XrInstance instance, XrSystemId systemId, XrViewConfigurationType viewConfigurationType, uint32_t capacity, uint32_t* count, XrEnvironmentBlendMode* modes);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrCreateSession(XrInstance instance, const XrSessionCreateInfo* createInfo, XrSession* session);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrDestroySession(XrSession session);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrEnumerateReferenceSpaces(XrSession session, uint32_t capacity, uint32_t* count, XrReferenceSpaceType* spaces);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrCreateReferenceSpace(XrSession session, const XrReferenceSpaceCreateInfo* createInfo, XrSpace* space);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrGetReferenceSpaceBoundsRect(XrSession session, XrReferenceSpaceType referenceSpaceType, XrExtent2Df* bounds);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrCreateActionSpace(XrSession session, const XrActionSpaceCreateInfo* createInfo, XrSpace* space);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrLocateSpace(XrSpace space, XrSpace baseSpace, XrTime time, XrSpaceLocation* location);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrLocateSpaces(XrSession session, const XrSpacesLocateInfo* locateInfo, XrSpaceLocations* spaceLocations);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrDestroySpace(XrSpace space);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrEnumerateViewConfigurations(XrInstance instance, XrSystemId systemId, uint32_t capacity, uint32_t* count, XrViewConfigurationType* types);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrGetViewConfigurationProperties(XrInstance instance, XrSystemId systemId, XrViewConfigurationType type, XrViewConfigurationProperties* properties);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrEnumerateViewConfigurationViews(XrInstance instance, XrSystemId systemId, XrViewConfigurationType type, uint32_t capacity, uint32_t* count, XrViewConfigurationView* views);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrEnumerateSwapchainFormats(XrSession session, uint32_t capacity, uint32_t* count, int64_t* formats);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrCreateSwapchain(XrSession session, const XrSwapchainCreateInfo* createInfo, XrSwapchain* swapchain);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrDestroySwapchain(XrSwapchain swapchain);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrEnumerateSwapchainImages(XrSwapchain swapchain, uint32_t capacity, uint32_t* count, XrSwapchainImageBaseHeader* images);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrAcquireSwapchainImage(XrSwapchain swapchain, const XrSwapchainImageAcquireInfo* acquireInfo, uint32_t* index);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrWaitSwapchainImage(XrSwapchain swapchain, const XrSwapchainImageWaitInfo* waitInfo);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrReleaseSwapchainImage(XrSwapchain swapchain, const XrSwapchainImageReleaseInfo* releaseInfo);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrBeginSession(XrSession session, const XrSessionBeginInfo* beginInfo);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrEndSession(XrSession session);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrRequestExitSession(XrSession session);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL agentxrRequestExitActiveSession();
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrWaitFrame(XrSession session, const XrFrameWaitInfo* waitInfo, XrFrameState* frameState);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrBeginFrame(XrSession session, const XrFrameBeginInfo* beginInfo);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrEndFrame(XrSession session, const XrFrameEndInfo* endInfo);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrLocateViews(XrSession session, const XrViewLocateInfo* locateInfo, XrViewState* viewState, uint32_t capacity, uint32_t* count, XrView* views);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrStringToPath(XrInstance instance, const char* pathString, XrPath* path);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrPathToString(XrInstance instance, XrPath path, uint32_t capacity, uint32_t* count, char* buffer);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrCreateActionSet(XrInstance instance, const XrActionSetCreateInfo* createInfo, XrActionSet* actionSet);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrDestroyActionSet(XrActionSet actionSet);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrCreateAction(XrActionSet actionSet, const XrActionCreateInfo* createInfo, XrAction* action);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrDestroyAction(XrAction action);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrSuggestInteractionProfileBindings(XrInstance instance, const XrInteractionProfileSuggestedBinding* suggestedBindings);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrAttachSessionActionSets(XrSession session, const XrSessionActionSetsAttachInfo* attachInfo);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrGetCurrentInteractionProfile(XrSession session, XrPath topLevelUserPath, XrInteractionProfileState* interactionProfile);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrGetActionStateBoolean(XrSession session, const XrActionStateGetInfo* getInfo, XrActionStateBoolean* state);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrGetActionStateFloat(XrSession session, const XrActionStateGetInfo* getInfo, XrActionStateFloat* state);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrGetActionStateVector2f(XrSession session, const XrActionStateGetInfo* getInfo, XrActionStateVector2f* state);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrGetActionStatePose(XrSession session, const XrActionStateGetInfo* getInfo, XrActionStatePose* state);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrSyncActions(XrSession session, const XrActionsSyncInfo* syncInfo);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrEnumerateBoundSourcesForAction(XrSession session, const XrBoundSourcesForActionEnumerateInfo* enumerateInfo, uint32_t capacity, uint32_t* count, XrPath* sources);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrGetInputSourceLocalizedName(XrSession session, const XrInputSourceLocalizedNameGetInfo* getInfo, uint32_t capacity, uint32_t* count, char* buffer);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrApplyHapticFeedback(XrSession session, const XrHapticActionInfo* actionInfo, const XrHapticBaseHeader* feedback);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrStopHapticFeedback(XrSession session, const XrHapticActionInfo* actionInfo);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrGetD3D12GraphicsRequirementsKHR(XrInstance instance, XrSystemId systemId, XrGraphicsRequirementsD3D12KHR* requirements);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrCreateHandTrackerEXT(XrSession session, const XrHandTrackerCreateInfoEXT* createInfo, XrHandTrackerEXT* handTracker);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrDestroyHandTrackerEXT(XrHandTrackerEXT handTracker);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrLocateHandJointsEXT(XrHandTrackerEXT handTracker, const XrHandJointsLocateInfoEXT* locateInfo, XrHandJointLocationsEXT* locations);
AGENTXR_API XRAPI_ATTR XrResult XRAPI_CALL xrNegotiateLoaderRuntimeInterface(const XrNegotiateLoaderInfo* loaderInfo, XrNegotiateRuntimeRequest* runtimeRequest);
}
