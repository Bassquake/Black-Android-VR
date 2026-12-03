// The headset (quest flavor): OpenXR through the Khronos loader, Vulkan made by OpenXR (XR_KHR_vulkan_enable2), the
// game's finished frame shown as a screen standing in the room (a quad layer in the LOCAL space, which the headset's
// recentre moves), and the Touch controllers read as the console's pad.
//
// Threads: the vulkan thread owns the instance, session, swapchain and the frame loop, and syncs the actions once a
// frame; the game thread only reads the last synced pad state and sets the rumble, both under g_input_lock.
#include "xr.h"

#ifdef BLACK_VR

#include <jni.h>
#include <unistd.h>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_VULKAN
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <vector>

#include "core/input.h"
#include "core/log.h"

namespace xr {

namespace {

XrInstance g_instance = XR_NULL_HANDLE;
XrSystemId g_system = XR_NULL_SYSTEM_ID;
XrSession g_session = XR_NULL_HANDLE;
XrSpace g_local = XR_NULL_HANDLE;
XrSwapchain g_screen = XR_NULL_HANDLE;
VkFormat g_view_format = VK_FORMAT_R8G8B8A8_UNORM;
std::vector<XrSwapchainImageVulkan2KHR> g_images;

XrSessionState g_state = XR_SESSION_STATE_UNKNOWN;
bool g_running = false;  // between xrBeginSession and xrEndSession
bool g_begun = false;    // xrBeginFrame called, xrEndFrame owed
bool g_acquired = false;  // a swapchain image is held this frame
bool g_drawn = false;     // the screen's image holds a frame: until then no layer is shown
XrTime g_display_time = 0;

// the screen: metres wide, its centre this far ahead of where the head was at the start (or the last recentre),
// and a little below the eyes, as a cinema screen is seen
constexpr float kScreenMetres = 3.0f;
constexpr float kScreenDistance = 2.5f;
constexpr float kScreenDrop = 0.15f;

// actions: the console pad's controls on the Touch controllers
XrActionSet g_set = XR_NULL_HANDLE;
enum Act { kMove, kLook, kFire, kAim, kA, kB, kX, kY, kGripL, kGripR, kThumbL, kThumbR, kMenu, kActs };
XrAction g_act[kActs] = {};
XrAction g_haptic = XR_NULL_HANDLE;
XrPath g_hand[2] = {};  // left, right

std::mutex g_input_lock;
input::Pad g_pad;           // as last synced
bool g_focused = false;     // the session has the input: the pad reads nothing otherwise
uint16_t g_rumble[2] = {};  // left, right motor, as the game last set them
uint16_t g_rumbling[2] = {};  // as the controllers were last told

bool Check(XrResult r, const char* what) {
    if (XR_SUCCEEDED(r)) return true;
    char name[XR_MAX_RESULT_STRING_SIZE] = {};
    if (g_instance) xrResultToString(g_instance, r, name);
    LOGE("xr: %s failed: %s (%d)", what, name[0] ? name : "?", int(r));
    return false;
}

template <typename F>
F Proc(const char* name) {
    PFN_xrVoidFunction f = nullptr;
    xrGetInstanceProcAddr(g_instance, name, &f);
    return reinterpret_cast<F>(f);
}

XrPath Path(const char* s) {
    XrPath p = XR_NULL_PATH;
    xrStringToPath(g_instance, s, &p);
    return p;
}

// the activity and the Java VM, which the loader and the instance are handed
bool AndroidContext(JavaVM*& vm, jobject& activity) {
    auto* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (!env || env->GetJavaVM(&vm) != JNI_OK) return false;
    static jobject global = nullptr;
    if (!global) {
        jobject local = static_cast<jobject>(SDL_GetAndroidActivity());
        if (!local) return false;
        global = env->NewGlobalRef(local);
        env->DeleteLocalRef(local);
    }
    activity = global;
    return activity != nullptr;
}

bool CreateXrInstance() {
    JavaVM* vm = nullptr;
    jobject activity = nullptr;
    if (!AndroidContext(vm, activity)) {
        LOGE("xr: no Android activity to start OpenXR with");
        return false;
    }
    PFN_xrInitializeLoaderKHR init = nullptr;
    xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", reinterpret_cast<PFN_xrVoidFunction*>(&init));
    if (!init) {
        LOGE("xr: the loader has no xrInitializeLoaderKHR");
        return false;
    }
    XrLoaderInitInfoAndroidKHR li{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
    li.applicationVM = vm;
    li.applicationContext = activity;
    if (!Check(init(reinterpret_cast<const XrLoaderInitInfoBaseHeaderKHR*>(&li)), "xrInitializeLoaderKHR")) return false;

    const char* exts[] = {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME, XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME};
    XrInstanceCreateInfoAndroidKHR ai{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    ai.applicationVM = vm;
    ai.applicationActivity = activity;
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO, &ai};
    std::strncpy(ci.applicationInfo.applicationName, "Black", XR_MAX_APPLICATION_NAME_SIZE - 1);
    std::strncpy(ci.applicationInfo.engineName, "XboxXBE-Recomp", XR_MAX_ENGINE_NAME_SIZE - 1);
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;  // what every Quest runtime takes
    ci.enabledExtensionCount = 2;
    ci.enabledExtensionNames = exts;
    if (!Check(xrCreateInstance(&ci, &g_instance), "xrCreateInstance")) return false;

    XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
    xrGetInstanceProperties(g_instance, &ip);
    LOGR("XR: %s %u.%u.%u", ip.runtimeName, XR_VERSION_MAJOR(ip.runtimeVersion), XR_VERSION_MINOR(ip.runtimeVersion),
         XR_VERSION_PATCH(ip.runtimeVersion));
    XrSystemGetInfo si{XR_TYPE_SYSTEM_GET_INFO};
    si.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!Check(xrGetSystem(g_instance, &si, &g_system), "xrGetSystem")) return false;
    XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
    xrGetSystemProperties(g_instance, g_system, &sp);
    LOGR("XR: %s, %ux%u swapchains at most", sp.systemName, sp.graphicsProperties.maxSwapchainImageWidth,
         sp.graphicsProperties.maxSwapchainImageHeight);
    // the spec has the requirements asked for before a session; the backend's Vulkan 1.1 is within them on Quest
    XrGraphicsRequirementsVulkan2KHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
    auto requirements = Proc<PFN_xrGetVulkanGraphicsRequirements2KHR>("xrGetVulkanGraphicsRequirements2KHR");
    if (!requirements || !Check(requirements(g_instance, g_system, &req), "xrGetVulkanGraphicsRequirements2KHR"))
        return false;
    return true;
}

bool CreateActions() {
    XrActionSetCreateInfo si{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(si.actionSetName, "gameplay");
    std::strcpy(si.localizedActionSetName, "Gameplay");
    if (!Check(xrCreateActionSet(g_instance, &si, &g_set), "xrCreateActionSet")) return false;
    g_hand[0] = Path("/user/hand/left");
    g_hand[1] = Path("/user/hand/right");

    struct Def {
        Act act;
        const char* name;
        XrActionType type;
        const char* binding;
    };
    const Def defs[] = {
        {kMove, "move", XR_ACTION_TYPE_VECTOR2F_INPUT, "/user/hand/left/input/thumbstick"},
        {kLook, "look", XR_ACTION_TYPE_VECTOR2F_INPUT, "/user/hand/right/input/thumbstick"},
        {kFire, "fire", XR_ACTION_TYPE_FLOAT_INPUT, "/user/hand/right/input/trigger/value"},
        {kAim, "aim", XR_ACTION_TYPE_FLOAT_INPUT, "/user/hand/left/input/trigger/value"},
        {kA, "button_a", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/right/input/a/click"},
        {kB, "button_b", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/right/input/b/click"},
        {kX, "button_x", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/left/input/x/click"},
        {kY, "button_y", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/left/input/y/click"},
        {kGripL, "grip_left", XR_ACTION_TYPE_FLOAT_INPUT, "/user/hand/left/input/squeeze/value"},
        {kGripR, "grip_right", XR_ACTION_TYPE_FLOAT_INPUT, "/user/hand/right/input/squeeze/value"},
        {kThumbL, "thumb_left", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/left/input/thumbstick/click"},
        {kThumbR, "thumb_right", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/right/input/thumbstick/click"},
        {kMenu, "menu", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/left/input/menu/click"},
    };
    std::vector<XrActionSuggestedBinding> bindings;
    for (const Def& d : defs) {
        XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
        ai.actionType = d.type;
        std::strcpy(ai.actionName, d.name);
        std::strcpy(ai.localizedActionName, d.name);
        if (!Check(xrCreateAction(g_set, &ai, &g_act[d.act]), "xrCreateAction")) return false;
        bindings.push_back({g_act[d.act], Path(d.binding)});
    }
    XrActionCreateInfo hi{XR_TYPE_ACTION_CREATE_INFO};
    hi.actionType = XR_ACTION_TYPE_VIBRATION_OUTPUT;
    std::strcpy(hi.actionName, "rumble");
    std::strcpy(hi.localizedActionName, "Rumble");
    hi.countSubactionPaths = 2;
    hi.subactionPaths = g_hand;
    if (!Check(xrCreateAction(g_set, &hi, &g_haptic), "xrCreateAction")) return false;
    bindings.push_back({g_haptic, Path("/user/hand/left/output/haptic")});
    bindings.push_back({g_haptic, Path("/user/hand/right/output/haptic")});

    XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = Path("/interaction_profiles/oculus/touch_controller");
    sb.countSuggestedBindings = uint32_t(bindings.size());
    sb.suggestedBindings = bindings.data();
    return Check(xrSuggestInteractionProfileBindings(g_instance, &sb), "xrSuggestInteractionProfileBindings");
}

bool CreateScreen() {
    uint32_t n = 0;
    xrEnumerateSwapchainFormats(g_session, 0, &n, nullptr);
    std::vector<int64_t> formats(n);
    xrEnumerateSwapchainFormats(g_session, n, &n, formats.data());
    // sRGB, as the compositor wants: the frame's bytes are already encoded, so the images are written through a
    // UNORM view (mutable format) and the compositor decodes them once
    VkFormat want[] = {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB};
    VkFormat chosen = VK_FORMAT_UNDEFINED;
    for (VkFormat f : want)
        if (std::find(formats.begin(), formats.end(), int64_t(f)) != formats.end()) {
            chosen = f;
            break;
        }
    if (chosen == VK_FORMAT_UNDEFINED) {
        LOGE("xr: the runtime offers no sRGB swapchain format");
        return false;
    }
    XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT |
                    XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT;
    ci.format = chosen;
    ci.sampleCount = 1;
    ci.width = kScreenWidth;
    ci.height = kScreenHeight;
    ci.faceCount = 1;
    ci.arraySize = 1;
    ci.mipCount = 1;
    g_view_format = chosen == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM;
    if (!XR_SUCCEEDED(xrCreateSwapchain(g_session, &ci, &g_screen))) {
        // no mutable format: the sRGB view then, which encodes the frame a second time (too bright) but shows it
        LOGW("xr: no mutable-format swapchain, the screen will look washed out");
        ci.usageFlags &= ~XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT;
        g_view_format = chosen;
        if (!Check(xrCreateSwapchain(g_session, &ci, &g_screen), "xrCreateSwapchain")) return false;
    }
    xrEnumerateSwapchainImages(g_screen, 0, &n, nullptr);
    g_images.assign(n, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR});
    if (!Check(xrEnumerateSwapchainImages(g_screen, n, &n,
                                          reinterpret_cast<XrSwapchainImageBaseHeader*>(g_images.data())),
               "xrEnumerateSwapchainImages"))
        return false;
    LOGI("xr: screen %ux%u, %u images", kScreenWidth, kScreenHeight, n);
    return true;
}

void OnStateChanged(XrSessionState s) {
    static const char* names[] = {"unknown", "idle", "ready", "synchronized", "visible", "focused", "stopping",
                                  "loss pending", "exiting"};
    g_state = s;
    LOGI("xr: session %s", uint32_t(s) < std::size(names) ? names[s] : "?");
    switch (s) {
        case XR_SESSION_STATE_READY: {
            XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
            bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            g_running = Check(xrBeginSession(g_session, &bi), "xrBeginSession");
            break;
        }
        case XR_SESSION_STATE_STOPPING:
            xrEndSession(g_session);
            g_running = false;
            break;
        case XR_SESSION_STATE_EXITING:
        case XR_SESSION_STATE_LOSS_PENDING:
            g_running = false;
            break;
        default:
            break;
    }
    std::lock_guard lock(g_input_lock);
    g_focused = s == XR_SESSION_STATE_FOCUSED;
    if (!g_focused) g_pad = {};
}

void PollEvents() {
    XrEventDataBuffer e{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(g_instance, &e) == XR_SUCCESS) {
        if (e.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
            OnStateChanged(reinterpret_cast<XrEventDataSessionStateChanged&>(e).state);
        else if (e.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING)
            LOGW("xr: the runtime is going away");
        e = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

float Float(Act a) {
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = g_act[a];
    XrActionStateFloat s{XR_TYPE_ACTION_STATE_FLOAT};
    return XR_SUCCEEDED(xrGetActionStateFloat(g_session, &gi, &s)) && s.isActive ? s.currentState : 0.0f;
}
bool Bool(Act a) {
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = g_act[a];
    XrActionStateBoolean s{XR_TYPE_ACTION_STATE_BOOLEAN};
    return XR_SUCCEEDED(xrGetActionStateBoolean(g_session, &gi, &s)) && s.isActive && s.currentState;
}
XrVector2f Stick(Act a) {
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = g_act[a];
    XrActionStateVector2f s{XR_TYPE_ACTION_STATE_VECTOR2F};
    return XR_SUCCEEDED(xrGetActionStateVector2f(g_session, &gi, &s)) && s.isActive ? s.currentState : XrVector2f{};
}

int16_t Axis(float v) { return int16_t(std::clamp(v, -1.0f, 1.0f) * 32767.0f); }
uint8_t Analog(float v) { return uint8_t(std::clamp(v, 0.0f, 1.0f) * 255.0f); }

// the motors onto the hands: the left (low) motor the left controller, the right (high) the right
void ApplyRumble() {
    uint16_t want[2];
    {
        std::lock_guard lock(g_input_lock);
        want[0] = g_focused ? g_rumble[0] : 0;
        want[1] = g_focused ? g_rumble[1] : 0;
    }
    for (int h = 0; h < 2; h++) {
        XrHapticActionInfo hi{XR_TYPE_HAPTIC_ACTION_INFO};
        hi.action = g_haptic;
        hi.subactionPath = g_hand[h];
        if (want[h]) {
            // renewed each frame while it runs: a short pulse, so a frame that never comes stops it
            XrHapticVibration v{XR_TYPE_HAPTIC_VIBRATION};
            v.amplitude = float(want[h]) / 65535.0f;
            v.duration = 100'000'000;  // 100 ms
            v.frequency = XR_FREQUENCY_UNSPECIFIED;
            xrApplyHapticFeedback(g_session, &hi, reinterpret_cast<XrHapticBaseHeader*>(&v));
        } else if (g_rumbling[h]) {
            xrStopHapticFeedback(g_session, &hi);
        }
        g_rumbling[h] = want[h];
    }
}

void SyncInput() {
    XrActiveActionSet active{g_set, XR_NULL_PATH};
    XrActionsSyncInfo si{XR_TYPE_ACTIONS_SYNC_INFO};
    si.countActiveActionSets = 1;
    si.activeActionSets = &active;
    if (xrSyncActions(g_session, &si) != XR_SUCCESS) return;  // not focused: XR_SESSION_NOT_FOCUSED
    input::Pad p;
    p.connected = true;
    XrVector2f move = Stick(kMove), look = Stick(kLook);
    p.lx = Axis(move.x);
    p.ly = Axis(move.y);  // OpenXR's y is up, as the pad's
    p.rx = Axis(look.x);
    p.ry = Axis(look.y);
    // A B X Y black white left trigger right trigger
    p.analog[0] = Bool(kA) ? 0xFF : 0;
    p.analog[1] = Bool(kB) ? 0xFF : 0;
    p.analog[2] = Bool(kX) ? 0xFF : 0;
    p.analog[3] = Bool(kY) ? 0xFF : 0;
    p.analog[4] = Analog(Float(kGripR));
    p.analog[5] = Analog(Float(kGripL));
    p.analog[6] = Analog(Float(kAim));
    p.analog[7] = Analog(Float(kFire));
    // dpad up/down/left/right, start, back, left thumb, right thumb: the menu button is start, held with the left
    // grip it is back
    bool menu = Bool(kMenu), grip = Float(kGripL) > 0.5f;
    if (menu && !grip) p.buttons |= 1 << 4;
    if (menu && grip) p.buttons |= 1 << 5;
    if (Bool(kThumbL)) p.buttons |= 1 << 6;
    if (Bool(kThumbR)) p.buttons |= 1 << 7;
    std::lock_guard lock(g_input_lock);
    g_pad = p;
}

}  // namespace

bool CreateInstance(const VkInstanceCreateInfo& ci, VkInstance& out) {
    if (!CreateXrInstance()) return false;
    auto create = Proc<PFN_xrCreateVulkanInstanceKHR>("xrCreateVulkanInstanceKHR");
    if (!create) return false;
    XrVulkanInstanceCreateInfoKHR xi{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
    xi.systemId = g_system;
    xi.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    xi.vulkanCreateInfo = &ci;
    VkResult vr = VK_SUCCESS;
    if (!Check(create(g_instance, &xi, &out, &vr), "xrCreateVulkanInstanceKHR")) return false;
    if (vr != VK_SUCCESS) {
        LOGE("xr: vkCreateInstance through OpenXR failed (%d)", int(vr));
        return false;
    }
    return true;
}

VkPhysicalDevice PhysicalDevice(VkInstance instance) {
    auto get = Proc<PFN_xrGetVulkanGraphicsDevice2KHR>("xrGetVulkanGraphicsDevice2KHR");
    if (!get) return VK_NULL_HANDLE;
    XrVulkanGraphicsDeviceGetInfoKHR gi{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
    gi.systemId = g_system;
    gi.vulkanInstance = instance;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    Check(get(g_instance, &gi, &pd), "xrGetVulkanGraphicsDevice2KHR");
    return pd;
}

bool CreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo& ci, VkDevice& out) {
    auto create = Proc<PFN_xrCreateVulkanDeviceKHR>("xrCreateVulkanDeviceKHR");
    if (!create) return false;
    XrVulkanDeviceCreateInfoKHR xi{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
    xi.systemId = g_system;
    xi.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    xi.vulkanPhysicalDevice = pd;
    xi.vulkanCreateInfo = &ci;
    VkResult vr = VK_SUCCESS;
    if (!Check(create(g_instance, &xi, &out, &vr), "xrCreateVulkanDeviceKHR")) return false;
    if (vr != VK_SUCCESS) {
        LOGE("xr: vkCreateDevice through OpenXR failed (%d)", int(vr));
        return false;
    }
    return true;
}

bool StartSession(VkInstance instance, VkPhysicalDevice pd, VkDevice dev, uint32_t queue_family) {
    if (!CreateActions()) return false;
    XrGraphicsBindingVulkan2KHR gb{XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
    gb.instance = instance;
    gb.physicalDevice = pd;
    gb.device = dev;
    gb.queueFamilyIndex = queue_family;
    gb.queueIndex = 0;
    XrSessionCreateInfo si{XR_TYPE_SESSION_CREATE_INFO, &gb};
    si.systemId = g_system;
    if (!Check(xrCreateSession(g_instance, &si, &g_session), "xrCreateSession")) return false;
    XrSessionActionSetsAttachInfo ai{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    ai.countActionSets = 1;
    ai.actionSets = &g_set;
    if (!Check(xrAttachSessionActionSets(g_session, &ai), "xrAttachSessionActionSets")) return false;
    XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    rs.poseInReferenceSpace.orientation.w = 1;
    if (!Check(xrCreateReferenceSpace(g_session, &rs, &g_local), "xrCreateReferenceSpace")) return false;
    return CreateScreen();
}

VkFormat ScreenFormat() { return g_view_format; }
uint32_t ScreenImageCount() { return uint32_t(g_images.size()); }
VkImage ScreenImage(uint32_t i) { return i < g_images.size() ? g_images[i].image : VK_NULL_HANDLE; }

bool BeginFrame(uint32_t& image) {
    g_begun = g_acquired = false;
    if (!g_session) return false;
    PollEvents();
    if (!g_running) {
        // no frames are wanted until the session is ready again: the game runs on, a little slower
        usleep(10'000);
        return false;
    }
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    if (!Check(xrWaitFrame(g_session, nullptr, &fs), "xrWaitFrame")) return false;
    if (!Check(xrBeginFrame(g_session, nullptr), "xrBeginFrame")) return false;
    g_begun = true;
    g_display_time = fs.predictedDisplayTime;
    SyncInput();
    ApplyRumble();
    if (!fs.shouldRender) return false;
    if (!Check(xrAcquireSwapchainImage(g_screen, nullptr, &image), "xrAcquireSwapchainImage")) return false;
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = 500'000'000;  // 0.5 s, as the window's acquire
    if (!Check(xrWaitSwapchainImage(g_screen, &wi), "xrWaitSwapchainImage")) {
        xrReleaseSwapchainImage(g_screen, nullptr);
        return false;
    }
    g_acquired = true;
    return true;
}

void EndFrame() {
    if (!g_begun) return;
    g_begun = false;
    if (g_acquired) {
        xrReleaseSwapchainImage(g_screen, nullptr);
        g_acquired = false;
        g_drawn = true;
    }
    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    quad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    quad.space = g_local;
    quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad.subImage.swapchain = g_screen;
    quad.subImage.imageRect = {{0, 0}, {int32_t(kScreenWidth), int32_t(kScreenHeight)}};
    quad.pose.orientation.w = 1;
    quad.pose.position = {0, -kScreenDrop, -kScreenDistance};
    quad.size = {kScreenMetres, kScreenMetres * float(kScreenHeight) / float(kScreenWidth)};
    const XrCompositionLayerBaseHeader* layers[] = {reinterpret_cast<XrCompositionLayerBaseHeader*>(&quad)};
    XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};
    ei.displayTime = g_display_time;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = g_drawn ? 1 : 0;
    ei.layers = layers;
    Check(xrEndFrame(g_session, &ei), "xrEndFrame");
}

void Merge(int port, input::Pad& p) {
    if (port != 0) return;
    std::lock_guard lock(g_input_lock);
    if (!g_focused) return;
    const input::Pad& x = g_pad;
    p.connected = true;
    p.buttons |= x.buttons;
    for (int i = 0; i < 8; i++) p.analog[i] = std::max(p.analog[i], x.analog[i]);
    auto further = [](int16_t& to, int16_t v) { if (std::abs(int(v)) > std::abs(int(to))) to = v; };
    further(p.lx, x.lx);
    further(p.ly, x.ly);
    further(p.rx, x.rx);
    further(p.ry, x.ry);
}

void Rumble(int port, uint16_t left, uint16_t right) {
    if (port != 0) return;
    std::lock_guard lock(g_input_lock);
    g_rumble[0] = left;
    g_rumble[1] = right;
}

}  // namespace xr

#else  // the android flavor: no headset

namespace xr {
bool CreateInstance(const VkInstanceCreateInfo&, VkInstance&) { return false; }
VkPhysicalDevice PhysicalDevice(VkInstance) { return VK_NULL_HANDLE; }
bool CreateDevice(VkPhysicalDevice, const VkDeviceCreateInfo&, VkDevice&) { return false; }
bool StartSession(VkInstance, VkPhysicalDevice, VkDevice, uint32_t) { return false; }
VkFormat ScreenFormat() { return VK_FORMAT_UNDEFINED; }
uint32_t ScreenImageCount() { return 0; }
VkImage ScreenImage(uint32_t) { return VK_NULL_HANDLE; }
bool BeginFrame(uint32_t&) { return false; }
void EndFrame() {}
void Merge(int, input::Pad&) {}
void Rumble(int, uint16_t, uint16_t) {}
}  // namespace xr

#endif
