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
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

#include "common/menu.h"
#include "common/options.h"
#include "core/input.h"
#include "core/log.h"
#include "host.h"

namespace xr {

namespace {

XrInstance g_instance = XR_NULL_HANDLE;
XrSystemId g_system = XR_NULL_SYSTEM_ID;
XrSession g_session = XR_NULL_HANDLE;
XrSpace g_local = XR_NULL_HANDLE;
XrSwapchain g_screen = XR_NULL_HANDLE;
VkFormat g_view_format = VK_FORMAT_R8G8B8A8_UNORM;
std::vector<XrSwapchainImageVulkan2KHR> g_images;
// each eye's swapchain, at the size the headset recommends
XrSwapchain g_eye_chain[2] = {};
std::vector<XrSwapchainImageVulkan2KHR> g_eye_images[2];
VkExtent2D g_eye_extent{1440, 1584};  // Quest 2's, until the runtime says
VkExtent2D g_eye_recommended{1440, 1584};
uint32_t g_eye_percent = 100;

XrSessionState g_state = XR_SESSION_STATE_UNKNOWN;
bool g_running = false;  // between xrBeginSession and xrEndSession
bool g_begun = false;    // xrBeginFrame called, xrEndFrame owed
XrSwapchain g_acquired = XR_NULL_HANDLE;  // the swapchain an image is held from this frame
Frame g_frame;            // what this frame draws into
bool g_drawn = false;     // the screen's image holds a frame: until then no layer is shown
XrTime g_display_time = 0;
XrDuration g_period = 13'888'889;  // 72 Hz, until the runtime says
bool g_refresh_ext = false;         // XR_FB_display_refresh_rate
std::vector<float> g_rates;         // the display's refresh rates
float g_rate_asked = 0;             // the rate last asked for (ApplyRefresh)
std::atomic<XrTime> g_latest_time{0};  // g_display_time for the game thread

// head aim: the head's space; on the render thread, the head's yaw and pitch (radians, OpenXR's: yaw left, pitch
// up) the frame's game camera was made with, so the eyes are drawn relative to it (DrawnHead)
XrSpace g_head = XR_NULL_HANDLE;
std::atomic<bool> g_used_on{false};

// snap turn (Merge, game thread): degrees a flick of the right stick turns, where it counts and lets go; the turns
// owed to the game's yaw (TakeSnap)
constexpr float kSnapDegrees = 30.0f;
constexpr float kSnapAt = 0.7f, kSnapRelease = 0.3f;
constexpr float kDpadAt = 0.6f;
std::atomic<float> g_snap{0};
bool g_snap_held = false;
bool g_panel_combo = false;  // both thumbsticks held: the panel toggled once
float g_grip[2] = {};         // left, right: the grips, under g_input_lock
// game thread (Merge): the right grip's tap onto the left trigger
constexpr int kGripPulse = 4;
bool g_grip_was_held = false, g_grip_switched = false;
int g_grip_pulse = 0;
std::atomic<float> g_used_yaw{0}, g_used_pitch{0};

// hand aim: the right controller's aim space, its pose as the eye being drawn sees it (g_draw's time), and on the
// render thread whether the draws are the first person models (GunPass)
XrSpace g_hand_space = XR_NULL_HANDLE;  // the gun hand's aim (Hands), one of g_aim_spaces
XrSpace g_aim_spaces[2] = {};          // left, right
std::atomic<bool> g_two_hands{false};  // the other hand's grip held: the gun points at it (LocateGun)
std::atomic<bool> g_two_handed{true};  // SetTwoHanded: the gun in hand is held so
XrPosef g_draw_hand{};
bool g_draw_hand_ok = false;  // seen once: then kept, the last pose while it is not tracked
bool g_draw_hand_tracked = false;
bool g_gun_pass = false;
// where the game holds the gun's grip, in its camera's space (metres: right, up, forward): moved onto the hand
constexpr float kGunAnchor[3] = {0.12f, -0.10f, 0.33f};
// then, after the gun's own turn (SetGunTurn), the gun that much to the right on the hand: so a turned gun moves the
// same way as the rest
constexpr float kGunSide = 0.04f;
constexpr float kLeftHandShift = 0.05f;  // metres right, in the left hand: the guns sit on its controller (user-tuned)
std::atomic<float> g_gun_back{0.0f};
std::atomic<float> g_gun_turn[3] = {0.0f, 0.0f, 0.0f};  // SetGunTurn: pitch, yaw, roll, degrees
std::atomic<float> g_gun_rest{1.0f};
std::atomic<float> g_gun_side{0.0f};  // SetGunSide                    // SetGunRest: the share of it taken
std::atomic<bool> g_grip_fires{false};  // SetGripFires: the right grip's tap is the left trigger  // SetGunBack: the grip that much nearer the camera
// the game thread's: the hand where Aim found it, and the turn the game camera took from it (AimUsed)
XrPosef g_aim_pose{};
XrQuaternionf g_aim_head{0, 0, 0, 1};  // the head's whole turn (roll too) where Aim found it: the HUD's panel's
bool g_aim_ok = false;
float g_aim_used[2] = {};  // yaw, pitch: radians, OpenXR's

// stereo: the frame being drawn draws g_eye from g_draw (pose and field of view); each eye's image was last drawn
// from g_shown, which the compositor is told so it moves the picture to where the head is now
bool g_stereo = false;
int g_eye = 1;
XrView g_draw{XR_TYPE_VIEW};
XrView g_shown[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
bool g_eye_ready[2] = {};
std::atomic<bool> g_in_play{false};  // as the last frame found it, for the game thread

// the screen: metres wide, its centre this far ahead of where the head was at the start (or the last recentre),
// and a little below the eyes, as a cinema screen is seen
constexpr float kScreenMetres = 3.0f;
constexpr float kScreenDistance = 2.5f;
constexpr float kScreenDrop = 0.15f;

// actions: the console pad's controls on the Touch controllers
XrActionSet g_set = XR_NULL_HANDLE;
// each a part both controllers have, read for one hand (Left Hand swaps which does what); the menu button the left's
// alone. Lower and upper: A and B on the right, X and Y on the left
enum Act { kStick, kTrigger, kLower, kUpper, kGrip, kThumb, kMenu, kHandPose, kActs };

// the hand that holds the gun, aims, fires and looks: 0 left with the Left Hand option, else 1 right; the other moves
int GunHand() { return game::Opt().left_hand ? 0 : 1; }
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

    std::vector<const char*> exts = {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME, XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME};
    // the display's refresh rate, where the runtime has it (HEADSET REFRESH RATE)
    uint32_t count = 0;
    xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr);
    std::vector<XrExtensionProperties> have(count, {XR_TYPE_EXTENSION_PROPERTIES});
    xrEnumerateInstanceExtensionProperties(nullptr, count, &count, have.data());
    for (const XrExtensionProperties& e : have)
        if (std::strcmp(e.extensionName, XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME) == 0) g_refresh_ext = true;
    if (g_refresh_ext) exts.push_back(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    XrInstanceCreateInfoAndroidKHR ai{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    ai.applicationVM = vm;
    ai.applicationActivity = activity;
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO, &ai};
    std::strncpy(ci.applicationInfo.applicationName, "Black", XR_MAX_APPLICATION_NAME_SIZE - 1);
    std::strncpy(ci.applicationInfo.engineName, "XboxXBE-Recomp", XR_MAX_ENGINE_NAME_SIZE - 1);
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;  // what every Quest runtime takes
    ci.enabledExtensionCount = uint32_t(exts.size());
    ci.enabledExtensionNames = exts.data();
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
        {kStick, "stick", XR_ACTION_TYPE_VECTOR2F_INPUT, "input/thumbstick"},
        {kTrigger, "trigger", XR_ACTION_TYPE_FLOAT_INPUT, "input/trigger/value"},
        {kLower, "button_lower", XR_ACTION_TYPE_BOOLEAN_INPUT, nullptr},
        {kUpper, "button_upper", XR_ACTION_TYPE_BOOLEAN_INPUT, nullptr},
        {kGrip, "grip", XR_ACTION_TYPE_FLOAT_INPUT, "input/squeeze/value"},
        {kThumb, "thumb", XR_ACTION_TYPE_BOOLEAN_INPUT, "input/thumbstick/click"},
        {kMenu, "menu", XR_ACTION_TYPE_BOOLEAN_INPUT, nullptr},
        // a hand's aim: where the gun points, and the game camera with it
        {kHandPose, "hand_aim", XR_ACTION_TYPE_POSE_INPUT, "input/aim/pose"},
    };
    std::vector<XrActionSuggestedBinding> bindings;
    for (const Def& d : defs) {
        XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
        ai.actionType = d.type;
        std::strcpy(ai.actionName, d.name);
        std::strcpy(ai.localizedActionName, d.name);
        ai.countSubactionPaths = 2;
        ai.subactionPaths = g_hand;
        if (!Check(xrCreateAction(g_set, &ai, &g_act[d.act]), "xrCreateAction")) return false;
        const char* side[2] = {"/user/hand/left/", "/user/hand/right/"};
        const char* own[2] = {d.binding, d.binding};
        if (d.act == kLower) own[0] = "input/x/click", own[1] = "input/a/click";
        if (d.act == kUpper) own[0] = "input/y/click", own[1] = "input/b/click";
        if (d.act == kMenu) own[0] = "input/menu/click", own[1] = nullptr;
        for (int h = 0; h < 2; h++)
            if (own[h]) bindings.push_back({g_act[d.act], Path((std::string(side[h]) + own[h]).c_str())});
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

    // the eyes: as the screen's, at the size the headset recommends for its stereo view
    XrViewConfigurationView vc[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    uint32_t views = 0;
    if (!Check(xrEnumerateViewConfigurationViews(g_instance, g_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2,
                                                 &views, vc),
               "xrEnumerateViewConfigurationViews") ||
        views != 2)
        return false;
    // HEADSET RESOLUTION: the recommended size scaled, within what the headset takes
    g_eye_recommended = {vc[0].recommendedImageRectWidth, vc[0].recommendedImageRectHeight};
    g_eye_percent = std::clamp(game::Opt().headset_resolution, kHeadsetPercentMin, kHeadsetPercentMax);
    g_eye_extent = {std::min(g_eye_recommended.width * g_eye_percent / 100, vc[0].maxImageRectWidth),
                    std::min(g_eye_recommended.height * g_eye_percent / 100, vc[0].maxImageRectHeight)};
    ci.width = g_eye_extent.width;
    ci.height = g_eye_extent.height;
    for (int e = 0; e < 2; e++) {
        if (!Check(xrCreateSwapchain(g_session, &ci, &g_eye_chain[e]), "xrCreateSwapchain (eye)")) return false;
        xrEnumerateSwapchainImages(g_eye_chain[e], 0, &n, nullptr);
        g_eye_images[e].assign(n, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR});
        if (!Check(xrEnumerateSwapchainImages(g_eye_chain[e], n, &n,
                                              reinterpret_cast<XrSwapchainImageBaseHeader*>(g_eye_images[e].data())),
                   "xrEnumerateSwapchainImages (eye)"))
            return false;
    }
    LOGR("xr: eyes %ux%u (%u%% of %ux%u), %u images each", g_eye_extent.width, g_eye_extent.height, g_eye_percent,
         g_eye_recommended.width, g_eye_recommended.height, n);
    return true;
}

// a quaternion's rotation as a 3x3 matrix, column vectors: r[row][col]
XrQuaternionf QMul(const XrQuaternionf& a, const XrQuaternionf& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

XrVector3f QRotate(const XrQuaternionf& q, const XrVector3f& v) {
    XrQuaternionf p{v.x, v.y, v.z, 0}, c{-q.x, -q.y, -q.z, q.w};
    XrQuaternionf r = QMul(QMul(q, p), c);
    return {r.x, r.y, r.z};
}

// two-handed: the gun hand's pose turned to point at the other hand (its aim pose), its roll kept as near the gun
// hand's as that allows. Unchanged when the hands are too close to give a direction
constexpr float kTwoHandsNearest = 0.08f;  // metres
XrPosef PointAt(const XrPosef& gun, const XrVector3f& other) {
    XrVector3f d{other.x - gun.position.x, other.y - gun.position.y, other.z - gun.position.z};
    float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (len < kTwoHandsNearest) return gun;
    // the pose's axes: z back from ahead, y up as the gun hand's, x across them
    XrVector3f z{-d.x / len, -d.y / len, -d.z / len};
    XrVector3f up = QRotate(gun.orientation, {0, 1, 0});
    XrVector3f x{up.y * z.z - up.z * z.y, up.z * z.x - up.x * z.z, up.x * z.y - up.y * z.x};
    float xl = std::sqrt(x.x * x.x + x.y * x.y + x.z * x.z);
    if (xl < 1e-4f) return gun;
    x = {x.x / xl, x.y / xl, x.z / xl};
    XrVector3f y{z.y * x.z - z.z * x.y, z.z * x.x - z.x * x.z, z.x * x.y - z.y * x.x};
    // the rotation's columns x, y, z to a quaternion
    float m00 = x.x, m11 = y.y, m22 = z.z, tr = m00 + m11 + m22;
    XrQuaternionf q;
    if (tr > 0) {
        float k = std::sqrt(tr + 1) * 2;
        q = {(y.z - z.y) / k, (z.x - x.z) / k, (x.y - y.x) / k, k / 4};
    } else if (m00 > m11 && m00 > m22) {
        float k = std::sqrt(1 + m00 - m11 - m22) * 2;
        q = {k / 4, (y.x + x.y) / k, (z.x + x.z) / k, (y.z - z.y) / k};
    } else if (m11 > m22) {
        float k = std::sqrt(1 + m11 - m00 - m22) * 2;
        q = {(y.x + x.y) / k, k / 4, (z.y + y.z) / k, (z.x - x.z) / k};
    } else {
        float k = std::sqrt(1 + m22 - m00 - m11) * 2;
        q = {(z.x + x.z) / k, (z.y + y.z) / k, k / 4, (x.y - y.x) / k};
    }
    XrPosef out = gun;
    out.orientation = q;
    return out;
}

// the gun hand's pose at a time, pointed at the other hand while its grip is held (two-handed), both tracked
bool LocateGun(XrTime when, XrPosef& pose) {
    XrSpaceLocation hand{XR_TYPE_SPACE_LOCATION};
    auto valid = [](const XrSpaceLocation& l) {
        return (l.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) &&
               (l.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT);
    };
    if (!g_hand_space || xrLocateSpace(g_hand_space, g_local, when, &hand) != XR_SUCCESS || !valid(hand)) return false;
    pose = hand.pose;
    if (!g_two_hands.load(std::memory_order_relaxed) || !g_two_handed.load(std::memory_order_relaxed)) return true;
    int other = 1 - GunHand();
    XrSpaceLocation off{XR_TYPE_SPACE_LOCATION};
    if (g_aim_spaces[other] && xrLocateSpace(g_aim_spaces[other], g_local, when, &off) == XR_SUCCESS && valid(off))
        pose = PointAt(hand.pose, off.pose.position);
    return true;
}

void Rotation(const XrQuaternionf& q, float r[3][3]) {
    float x = q.x, y = q.y, z = q.z, w = q.w;
    r[0][0] = 1 - 2 * (y * y + z * z), r[0][1] = 2 * (x * y - z * w), r[0][2] = 2 * (x * z + y * w);
    r[1][0] = 2 * (x * y + z * w), r[1][1] = 1 - 2 * (x * x + z * z), r[1][2] = 2 * (y * z - x * w);
    r[2][0] = 2 * (x * z - y * w), r[2][1] = 2 * (y * z + x * w), r[2][2] = 1 - 2 * (x * x + y * y);
}

// The camera's change for an eye, as a Direct3D row-vector matrix that follows the game's view (view' = view * m).
// The game camera stands at the tracking space's origin facing its -z (where the head faced at the last recentre),
// so the eye's pose in that space is its pose from the camera: a point in the camera's space goes into tracking
// space, then into the eye's. OpenXR's spaces have -z ahead, a left-handed camera (Direct3D's usual) +z: s flips z
// for that one.
void EyeMatrix(const XrPosef& eye, bool left_handed, float m[16]) {
    float r[3][3];
    Rotation(eye.orientation, r);
    const float s[3] = {1, 1, left_handed ? -1.0f : 1.0f};
    const float p[3] = {eye.position.x, eye.position.y, eye.position.z};
    // eye = s * r^T * (s * cam - p): m[row][col] = s[col] * r[row][col] * s[row], the last row -s * r^T * p
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) m[row * 4 + col] = s[col] * r[row][col] * s[row];
        m[row * 4 + 3] = 0;
    }
    for (int col = 0; col < 3; col++) {
        float d = r[0][col] * p[0] + r[1][col] * p[1] + r[2][col] * p[2];
        m[12 + col] = -s[col] * d;
    }
    m[15] = 1;
}

// whether the next frame draws an eye, which, and from where: the eyes take turns, each posed for when its
// frame will be shown
void PrepareNext() {
    // the settings panel is drawn on the screen, as the menus are
    bool play = g_running && host::Foreground() && touch::LookActive() && !app::MenuOpen() && g_eye_chain[0] &&
                g_eye_chain[1];
    g_in_play = play;
    if (!play || !g_display_time) {
        if (g_stereo) LOGR("xr: the screen");
        g_stereo = false;
        g_eye_ready[0] = g_eye_ready[1] = false;
        return;
    }
    XrViewLocateInfo li{XR_TYPE_VIEW_LOCATE_INFO};
    li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    li.displayTime = g_display_time + g_period;
    li.space = g_local;
    XrViewState vs{XR_TYPE_VIEW_STATE};
    XrView v[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    uint32_t n = 0;
    if (!XR_SUCCEEDED(xrLocateViews(g_session, &li, &vs, 2, &n, v)) || n != 2 ||
        !(vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
        g_stereo = false;
        return;
    }
    if (!g_stereo) LOGR("xr: stereo");
    g_stereo = true;
    g_eye ^= 1;
    g_draw = v[g_eye];
    // a controller held still a while stops being tracked: the hand stays where it was last seen, so the gun keeps
    // to it and the game's own first person models (arms, the gun at rest) do not come back
    XrPosef hand;
    bool tracked = LocateGun(li.displayTime, hand);
    if (tracked) g_draw_hand = hand;
    if (tracked != g_draw_hand_tracked)
        LOGR("xr: gun controller %s", tracked ? "tracked" : "not tracked: kept where it was last seen");
    g_draw_hand_tracked = tracked;
    g_draw_hand_ok = g_draw_hand_ok || tracked;
}

// a pose taken into the game camera's turn (yaw, pitch: radians, OpenXR's)
XrPosef RelativeTo(XrPosef pose, float yaw, float pitch) {
    float hy = yaw * 0.5f, hp = pitch * 0.5f;
    // the turn: yaw about y, then pitch about x; inverse by its conjugate
    XrQuaternionf qy{0, std::sin(hy), 0, std::cos(hy)}, qx{std::sin(hp), 0, 0, std::cos(hp)};
    XrQuaternionf t = QMul(qy, qx);
    XrQuaternionf inv{-t.x, -t.y, -t.z, t.w};
    pose.orientation = QMul(inv, pose.orientation);
    pose.position = QRotate(inv, pose.position);
    return pose;
}

// on the render thread: what the eyes and the gun are drawn relative to (g_used_*)
XrPosef RelativeToCamera(const XrPosef& pose) {
    return g_used_on ? RelativeTo(pose, g_used_yaw, g_used_pitch) : pose;
}

void PoseMatrix(const XrPosef& pose, bool left_handed, float m[16]);

// from the gun at rest in front of the camera to the hand (in the camera's turn): its grip to the origin, then
// into the hand's pose
void HandFromRest(const XrPosef& hand_in_camera, bool left_handed, float g[16]) {
    const float s = left_handed ? 1.0f : -1.0f;
    float z = kGunAnchor[2] - g_gun_back.load(std::memory_order_relaxed);
    float to_grip[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -kGunAnchor[0], -kGunAnchor[1], -s * z, 1};
    // the gun's own turn about its grip (SetGunTurn): yaw, then pitch, then roll, in the camera's space with ahead
    // as z (its sign the handedness's, so both agree)
    float deg[3];
    float share = g_gun_rest.load(std::memory_order_relaxed);
    for (int i = 0; i < 3; i++) deg[i] = g_gun_turn[i].load(std::memory_order_relaxed) * share;
    // in the left hand the gun's turn and its move across mirrored: a turn to the right one to the left
    float across = GunHand() == 0 ? -1.0f : 1.0f;
    deg[1] *= across;
    deg[2] *= across;
    const float k = 3.14159265f / 180;
    float cp = std::cos(deg[0] * k), sp = std::sin(deg[0] * k), cy = std::cos(deg[1] * k), sy = std::sin(deg[1] * k);
    float cr = std::cos(deg[2] * k), sr = std::sin(deg[2] * k);
    // column vectors: Ry(yaw) Rx(-pitch) Rz(roll), x right, y up, z ahead
    const float ry[3][3] = {{cy, 0, -sy}, {0, 1, 0}, {sy, 0, cy}};
    const float rx[3][3] = {{1, 0, 0}, {0, cp, sp}, {0, -sp, cp}};
    const float rz[3][3] = {{cr, -sr, 0}, {sr, cr, 0}, {0, 0, 1}};
    float t[3][3] = {}, rot[3][3] = {};
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            for (int m = 0; m < 3; m++) t[i][j] += ry[i][m] * rx[m][j];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            for (int m = 0; m < 3; m++) rot[i][j] += t[i][m] * rz[m][j];
    // row vectors (transposed), ahead mirrored to the rest space's z (s)
    const float sz[3] = {1, 1, -s};
    float turn[16] = {};
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) turn[i * 4 + j] = sz[i] * rot[j][i] * sz[j];
    turn[12] = across * (kGunSide + g_gun_side.load(std::memory_order_relaxed));
    if (across < 0) turn[12] += kLeftHandShift;
    turn[15] = 1;
    float hand[16], a[16];
    PoseMatrix(hand_in_camera, left_handed, hand);
    auto mul = [](const float* x, const float* y, float* out) {
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++)
                out[r * 4 + c] = x[r * 4] * y[c] + x[r * 4 + 1] * y[4 + c] + x[r * 4 + 2] * y[8 + c] +
                                 x[r * 4 + 3] * y[12 + c];
    };
    mul(to_grip, turn, a);
    mul(a, hand, g);
}

// a pose's own matrix (its space into the parent's), Direct3D row vectors: EyeMatrix's inverse
void PoseMatrix(const XrPosef& pose, bool left_handed, float m[16]) {
    float r[3][3];
    Rotation(pose.orientation, r);
    const float s[3] = {1, 1, left_handed ? -1.0f : 1.0f};
    const float p[3] = {pose.position.x, pose.position.y, pose.position.z};
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) m[row * 4 + col] = s[row] * r[col][row] * s[col];
        m[row * 4 + 3] = 0;
    }
    for (int col = 0; col < 3; col++) m[12 + col] = s[col] * p[col];
    m[15] = 1;
}

}  // namespace

bool InPlay() { return g_in_play; }

bool StereoFrame() { return g_stereo && g_frame.kind == Frame::kEye; }

bool Aim(float& yaw, float& pitch) {
    if (!g_in_play || !g_head || !g_hand_space) return false;
    XrTime t = g_latest_time.load();
    if (!t) return false;
    // where the head and the hand will be as the frame is seen: some frames on, as the game's frame waits its turn
    // to draw. The camera turns with the head (so the game culls what the eyes see); the hand is kept for the gun's
    // effects and the shots (HandDirection)
    XrTime when = t + 2 * g_period;
    // untracked (held still a while): where it was last seen, as the drawn hand
    XrPosef hand;
    bool tracked = LocateGun(when, hand);
    if (tracked) g_aim_pose = hand;
    g_aim_ok = g_aim_ok || tracked;
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    if (xrLocateSpace(g_head, g_local, when, &loc) != XR_SUCCESS ||
        !(loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT))
        return false;
    g_aim_head = loc.pose.orientation;
    XrVector3f f = QRotate(loc.pose.orientation, {0, 0, -1});
    constexpr float kDeg = 57.29578f;
    yaw = std::atan2(-f.x, -f.z) * kDeg;
    pitch = -std::asin(std::clamp(f.y, -1.0f, 1.0f)) * kDeg;
    return true;
}

void DrawnHead(bool on, float yaw, float pitch) {
    constexpr float kRad = 0.017453293f;
    g_used_yaw = yaw * kRad;
    g_used_pitch = -pitch * kRad;
    g_used_on = on;
}

void GunPass(bool on) { g_gun_pass = on; }

bool GunMatrix(bool left_handed, float g[16]) {
    if (!g_gun_pass || !StereoFrame() || !g_draw_hand_ok) return false;
    HandFromRest(RelativeToCamera(g_draw_hand), left_handed, g);
    return true;
}

void AimUsed(float yaw, float pitch) {
    constexpr float kRad = 0.017453293f;
    g_aim_used[0] = yaw * kRad;
    g_aim_used[1] = -pitch * kRad;
}

bool HandAngles(float& yaw, float& pitch) {
    if (!g_in_play || !g_aim_ok) return false;
    XrVector3f f = QRotate(g_aim_pose.orientation, {0, 0, -1});
    constexpr float kDeg = 57.29578f;
    yaw = std::atan2(-f.x, -f.z) * kDeg;
    pitch = -std::asin(std::clamp(f.y, -1.0f, 1.0f)) * kDeg;
    return true;
}

bool HandBasis(float rows[3][3]) {
    if (!g_in_play || !g_aim_ok) return false;
    // the hand's axes in the camera's space, Direct3D's (x right, y up, z ahead): OpenXR's z turned about
    XrPosef rel = RelativeTo(g_aim_pose, g_aim_used[0], g_aim_used[1]);
    const XrVector3f axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, -1}};
    for (int r = 0; r < 3; r++) {
        XrVector3f v = QRotate(rel.orientation, axes[r]);
        rows[r][0] = v.x;
        rows[r][1] = v.y;
        rows[r][2] = -v.z;
    }
    return true;
}

bool HandOnHead(float rows[3][3]) {
    if (!g_in_play || !g_aim_ok) return false;
    // the panel turns with the whole head, its roll and all, not the game camera's yaw and pitch
    XrQuaternionf inv{-g_aim_head.x, -g_aim_head.y, -g_aim_head.z, g_aim_head.w};
    XrQuaternionf rel = QMul(inv, g_aim_pose.orientation);
    const XrVector3f axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, -1}};
    for (int r = 0; r < 3; r++) {
        XrVector3f v = QRotate(rel, axes[r]);
        rows[r][0] = v.x;
        rows[r][1] = v.y;
        rows[r][2] = -v.z;
    }
    return true;
}

// a pose's axes in the camera's space, Direct3D's (x right, y up, z ahead): OpenXR's z turned about
static void Basis(const XrPosef& rel, float rows[3][3]) {
    const XrVector3f axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, -1}};
    for (int r = 0; r < 3; r++) {
        XrVector3f v = QRotate(rel.orientation, axes[r]);
        rows[r][0] = v.x;
        rows[r][1] = v.y;
        rows[r][2] = -v.z;
    }
}

bool DrawnBases(float hand[3][3], float body[3][3]) {
    if (!StereoFrame() || !g_draw_hand_ok || !g_used_on) return false;
    Basis(RelativeToCamera(g_draw_hand), hand);
    XrPosef still{};
    still.orientation.w = 1;
    Basis(RelativeToCamera(still), body);
    return true;
}

bool HandCamera(float g[16]) {
    if (!g_in_play || !g_aim_ok) return false;
    HandFromRest(RelativeTo(g_aim_pose, g_aim_used[0], g_aim_used[1]), true, g);
    return true;
}

bool GunWorld(const float* view, float w[16]) {
    if (!g_in_play || !g_aim_ok) return false;
    float g[16], inv[16], t[16];
    HandFromRest(RelativeTo(g_aim_pose, g_aim_used[0], g_aim_used[1]), true, g);
    // the view's inverse: a turn and a move, so its transpose and the move turned back
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) inv[r * 4 + c] = view[c * 4 + r];
        inv[r * 4 + 3] = 0;
    }
    for (int c = 0; c < 3; c++)
        inv[12 + c] = -(view[12] * inv[c] + view[13] * inv[4 + c] + view[14] * inv[8 + c]);
    inv[15] = 1;
    auto mul = [](const float* x, const float* y, float* o) {
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++)
                o[r * 4 + c] = x[r * 4] * y[c] + x[r * 4 + 1] * y[4 + c] + x[r * 4 + 2] * y[8 + c] +
                               x[r * 4 + 3] * y[12 + c];
    };
    mul(view, g, t);
    mul(t, inv, w);
    return true;
}

bool EyeTangents(float& l, float& r, float& u, float& d) {
    if (!StereoFrame()) return false;
    l = std::tan(g_draw.fov.angleLeft);
    r = std::tan(g_draw.fov.angleRight);
    u = std::tan(g_draw.fov.angleUp);
    d = std::tan(g_draw.fov.angleDown);
    return r > l && u > d;
}

// the eyes' zoom: half the game's, scopes' at most 2: enough to help the aim, little enough to keep the head's turn
// near the world's
constexpr float kZoomShare = 0.5f;
constexpr float kZoomMost = 2.0f;
std::atomic<float> g_eye_zoom{1.0f};

void SetAimZoom(float game_zoom) {
    float z = 1 + (std::max(game_zoom, 1.0f) - 1) * kZoomShare;
    g_eye_zoom.store(std::min(z, kZoomMost), std::memory_order_relaxed);
}

float EyeZoom() { return g_eye_zoom.load(std::memory_order_relaxed); }

bool EyeCamera(const float* p, float eye[16], float proj[16]) {
    // a perspective projection, either hand: w is z (left) or -z (right)
    float hand = p[11];
    if (std::fabs(std::fabs(hand) - 1) > 1e-3f || std::fabs(p[15]) > 1e-3f || std::fabs(p[3]) > 1e-3f ||
        std::fabs(p[7]) > 1e-3f)
        return false;
    bool left = hand > 0;
    // the game's near and far: left f / (f - n) and -n f / (f - n), right f / (n - f) and n f / (n - f)
    float a = p[10], b = p[14];
    float n = left ? -b / a : b / a;
    float d = left ? 1 - a : 1 + a;
    float f = std::fabs(d) > 1e-6f ? b / d : 1e6f;  // an infinite far plane: far enough
    if (!(n > 0) || !(f > n)) return false;
    // head aim: the game camera already turned with the head (yaw, pitch); the eye is taken relative to that turn,
    // leaving it its offset, the roll and what the head moved since
    EyeMatrix(RelativeToCamera(g_draw.pose), left, eye);
    float l = std::tan(g_draw.fov.angleLeft), r = std::tan(g_draw.fov.angleRight);
    float u = std::tan(g_draw.fov.angleUp), dn = std::tan(g_draw.fov.angleDown);
    std::memset(proj, 0, 16 * sizeof(float));
    // the aim's zoom: the same image over a narrower view (the off-centre terms are ratios, unchanged)
    float zoom = EyeZoom();
    proj[0] = zoom * 2 / (r - l);
    proj[5] = zoom * 2 / (u - dn);
    // the off-centre terms take w's sign: x' = x * 2 / (r - l) - w * (r + l) / (r - l)
    proj[8] = hand * -(r + l) / (r - l);
    proj[9] = hand * -(u + dn) / (u - dn);
    proj[10] = left ? f / (f - n) : f / (n - f);
    proj[11] = hand;
    proj[14] = left ? -n * f / (f - n) : n * f / (n - f);
    return true;
}

namespace {

void OnStateChanged(XrSessionState s) {
    static const char* names[] = {"unknown", "idle", "ready", "synchronized", "visible", "focused", "stopping",
                                  "loss pending", "exiting"};
    g_state = s;
    LOGR("xr: session %s", uint32_t(s) < std::size(names) ? names[s] : "?");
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
    if (!g_focused) {
        g_pad = {};
        g_grip[0] = g_grip[1] = 0;
    }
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

// a part of one hand: 0 left, 1 right
float Float(Act a, int hand) {
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = g_act[a];
    gi.subactionPath = g_hand[hand];
    XrActionStateFloat s{XR_TYPE_ACTION_STATE_FLOAT};
    return XR_SUCCEEDED(xrGetActionStateFloat(g_session, &gi, &s)) && s.isActive ? s.currentState : 0.0f;
}
bool Bool(Act a, int hand) {
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = g_act[a];
    gi.subactionPath = g_hand[hand];
    XrActionStateBoolean s{XR_TYPE_ACTION_STATE_BOOLEAN};
    return XR_SUCCEEDED(xrGetActionStateBoolean(g_session, &gi, &s)) && s.isActive && s.currentState;
}
XrVector2f Stick(Act a, int hand) {
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = g_act[a];
    gi.subactionPath = g_hand[hand];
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
        // the game's right motor the gun hand's, its left the other's (mirrored with Left Hand)
        int gun = GunHand();
        want[gun] = g_focused ? g_rumble[1] : 0;
        want[1 - gun] = g_focused ? g_rumble[0] : 0;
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

// the display's refresh rate as the option has it: the nearest the display has, asked for again when it changes
void ApplyRefresh() {
    if (!g_refresh_ext || !g_session) return;
    if (g_rates.empty()) {
        auto rates = Proc<PFN_xrEnumerateDisplayRefreshRatesFB>("xrEnumerateDisplayRefreshRatesFB");
        uint32_t n = 0;
        if (!rates || rates(g_session, 0, &n, nullptr) != XR_SUCCESS || !n) {
            g_refresh_ext = false;
            return;
        }
        g_rates.resize(n);
        rates(g_session, n, &n, g_rates.data());
        std::string list;
        for (float r : g_rates) list += std::to_string(int(r + 0.5f)) + " ";
        LOGR("xr: refresh rates %s", list.c_str());
    }
    float want = float(game::Opt().headset_refresh), best = g_rates[0];
    for (float r : g_rates)
        if (std::fabs(r - want) < std::fabs(best - want)) best = r;
    if (best == g_rate_asked) return;
    auto request = Proc<PFN_xrRequestDisplayRefreshRateFB>("xrRequestDisplayRefreshRateFB");
    if (request && Check(request(g_session, best), "xrRequestDisplayRefreshRateFB")) LOGR("xr: refresh rate %.0f Hz", best);
    g_rate_asked = best;
}

void SyncInput() {
    XrActiveActionSet active{g_set, XR_NULL_PATH};
    XrActionsSyncInfo si{XR_TYPE_ACTIONS_SYNC_INFO};
    si.countActiveActionSets = 1;
    si.activeActionSets = &active;
    if (xrSyncActions(g_session, &si) != XR_SUCCESS) return;  // not focused: XR_SESSION_NOT_FOCUSED
    input::Pad p;
    p.connected = true;
    // mirrored with Left Hand: the gun hand looks, fires and has A and B's places, the other moves, aims, X and Y
    int gun = GunHand(), other = 1 - gun;
    g_hand_space = g_aim_spaces[gun];
    XrVector2f move = Stick(kStick, other), look = Stick(kStick, gun);
    p.lx = Axis(move.x);
    p.ly = Axis(move.y);  // OpenXR's y is up, as the pad's
    p.rx = Axis(look.x);
    p.ry = Axis(look.y);
    // A B X Y black white left trigger right trigger
    p.analog[0] = Bool(kLower, gun) ? 0xFF : 0;
    p.analog[1] = Bool(kUpper, gun) ? 0xFF : 0;
    p.analog[2] = Bool(kLower, other) ? 0xFF : 0;
    p.analog[3] = Bool(kUpper, other) ? 0xFF : 0;
    // the grips are no buttons of the game's (the left grip's White skipped the music track): the left one is the
    // menu button's shift, the right one the stick's up and down onto the weapons in play (Merge)
    p.analog[4] = p.analog[5] = 0;
    // grip_l, grip_r: the other hand's and the gun hand's
    float grip_l = Float(kGrip, other), grip_r = Float(kGrip, gun);
    p.analog[6] = Analog(Float(kTrigger, other));
    p.analog[7] = Analog(Float(kTrigger, gun));
    // dpad up/down/left/right, start, back, left thumb, right thumb: the menu button is start, held with the left
    // grip it is back
    bool menu = Bool(kMenu, 0), grip = grip_l > 0.5f;
    if (menu && !grip) p.buttons |= 1 << 4;
    if (menu && grip) p.buttons |= 1 << 5;
    // both thumbsticks clicked together: the settings panel (cheats, weapons), which the keyboard has on F10
    bool thumb_l = Bool(kThumb, other), thumb_r = Bool(kThumb, gun);
    bool both = thumb_l && thumb_r;
    if (both && !g_panel_combo) app::ToggleMenu();
    g_panel_combo = both;
    if (thumb_l && !both) p.buttons |= 1 << 6;
    if (thumb_r && !both) p.buttons |= 1 << 7;
    std::lock_guard lock(g_input_lock);
    g_pad = p;
    g_grip[0] = grip_l;
    // the other hand's grip held: the gun two-handed, its barrel pointed at that hand
    g_two_hands.store(grip_l > 0.5f, std::memory_order_relaxed);
    g_grip[1] = grip_r;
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
    // the head, for head aim (HeadAim)
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    if (!Check(xrCreateReferenceSpace(g_session, &rs, &g_head), "xrCreateReferenceSpace view")) return false;
    XrActionSpaceCreateInfo as{XR_TYPE_ACTION_SPACE_CREATE_INFO};
    as.action = g_act[kHandPose];
    as.poseInActionSpace.orientation.w = 1;
    for (int h = 0; h < 2; h++) {
        as.subactionPath = g_hand[h];
        if (!Check(xrCreateActionSpace(g_session, &as, &g_aim_spaces[h]), "xrCreateActionSpace")) return false;
    }
    g_hand_space = g_aim_spaces[GunHand()];
    return CreateScreen();
}

VkFormat ScreenFormat() { return g_view_format; }
uint32_t ScreenImageCount() { return uint32_t(g_images.size()); }
VkImage ScreenImage(uint32_t i) { return i < g_images.size() ? g_images[i].image : VK_NULL_HANDLE; }

VkExtent2D EyeExtent() { return g_eye_extent; }
void EyeSizes(uint32_t& recommended_w, uint32_t& recommended_h, uint32_t& percent) {
    recommended_w = g_eye_recommended.width;
    recommended_h = g_eye_recommended.height;
    percent = g_eye_percent;
}
uint32_t EyeImageCount(int eye) { return uint32_t(g_eye_images[eye & 1].size()); }
VkImage EyeImage(int eye, uint32_t i) {
    const auto& im = g_eye_images[eye & 1];
    return i < im.size() ? im[i].image : VK_NULL_HANDLE;
}

void RenderSize(uint32_t& w, uint32_t& h) {
    w = g_eye_extent.width;
    h = g_eye_extent.height;
}

Frame BeginFrame() {
    g_begun = false;
    g_acquired = XR_NULL_HANDLE;
    g_frame = {};
    if (!g_session) return g_frame;
    PollEvents();
    if (!g_running) {
        // no frames are wanted until the session is ready again: the game runs on, a little slower
        usleep(10'000);
        return g_frame;
    }
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    if (!Check(xrWaitFrame(g_session, nullptr, &fs), "xrWaitFrame")) return g_frame;
    if (!Check(xrBeginFrame(g_session, nullptr), "xrBeginFrame")) return g_frame;
    g_begun = true;
    g_display_time = fs.predictedDisplayTime;
    if (fs.predictedDisplayPeriod > 0) g_period = fs.predictedDisplayPeriod;
    ApplyRefresh();
    g_latest_time.store(g_display_time);
    SyncInput();
    ApplyRumble();
    if (!fs.shouldRender) return g_frame;
    // the frame was drawn as PrepareNext said: an eye, or the screen
    XrSwapchain chain = g_stereo ? g_eye_chain[g_eye] : g_screen;
    uint32_t image = 0;
    if (!Check(xrAcquireSwapchainImage(chain, nullptr, &image), "xrAcquireSwapchainImage")) return g_frame;
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = 500'000'000;  // 0.5 s, as the window's acquire
    if (!Check(xrWaitSwapchainImage(chain, &wi), "xrWaitSwapchainImage")) {
        xrReleaseSwapchainImage(chain, nullptr);
        return g_frame;
    }
    g_acquired = chain;
    g_frame.kind = g_stereo ? Frame::kEye : Frame::kScreen;
    g_frame.eye = g_eye;
    g_frame.image = image;
    return g_frame;
}

void EndFrame() {
    if (!g_begun) {
        PrepareNext();
        return;
    }
    g_begun = false;
    if (g_acquired) {
        xrReleaseSwapchainImage(g_acquired, nullptr);
        g_acquired = XR_NULL_HANDLE;
        if (g_frame.kind == Frame::kEye) {
            g_shown[g_frame.eye] = g_draw;
            g_eye_ready[g_frame.eye] = true;
        } else {
            g_drawn = true;
        }
    }
    // in play both eyes, each from the pose it was drawn with, once each has been drawn
    XrCompositionLayerProjectionView pv[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                              {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    for (int e = 0; e < 2; e++) {
        pv[e].pose = g_shown[e].pose;
        pv[e].fov = g_shown[e].fov;
        pv[e].subImage.swapchain = g_eye_chain[e];
        pv[e].subImage.imageRect = {{0, 0}, {int32_t(g_eye_extent.width), int32_t(g_eye_extent.height)}};
    }
    XrCompositionLayerProjection proj{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    proj.space = g_local;
    proj.viewCount = 2;
    proj.views = pv;
    bool eyes = g_stereo && g_eye_ready[0] && g_eye_ready[1];

    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    quad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    quad.space = g_local;
    quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad.subImage.swapchain = g_screen;
    quad.subImage.imageRect = {{0, 0}, {int32_t(kScreenWidth), int32_t(kScreenHeight)}};
    quad.pose.orientation.w = 1;
    quad.pose.position = {0, -kScreenDrop, -kScreenDistance};
    quad.size = {kScreenMetres, kScreenMetres * float(kScreenHeight) / float(kScreenWidth)};
    const XrCompositionLayerBaseHeader* layers[1];
    XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};
    ei.displayTime = g_display_time;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layers = layers;
    if (eyes) {
        layers[0] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&proj);
        ei.layerCount = 1;
    } else if (!g_stereo && g_drawn) {
        layers[0] = reinterpret_cast<XrCompositionLayerBaseHeader*>(&quad);
        ei.layerCount = 1;
    }
    Check(xrEndFrame(g_session, &ei), "xrEndFrame");
    PrepareNext();
}

void Merge(int port, input::Pad& p) {
    if (port != 0) return;
    std::lock_guard lock(g_input_lock);
    // the panel open: the controllers are its (UiPad), not the game's
    if (!g_focused || app::MenuOpen()) return;
    const input::Pad& x = g_pad;
    p.connected = true;
    p.buttons |= x.buttons;
    for (int i = 0; i < 8; i++) p.analog[i] = std::max(p.analog[i], x.analog[i]);
    auto further = [](int16_t& to, int16_t v) { if (std::abs(int(v)) > std::abs(int(to))) to = v; };
    further(p.lx, x.lx);
    further(p.ly, x.ly);
    further(p.rx, x.rx);
    further(p.ry, x.ry);
    // the right stick. In play the head looks around, so the stick snaps the body round (left, right) and is the
    // dpad's up and down; a pitched camera under a level head would tilt the world, a smooth turn sicken. In the
    // menus it is the whole dpad
    float sx = x.rx / 32767.0f, sy = x.ry / 32767.0f;
    bool across = std::fabs(sx) > std::fabs(sy);  // the stick's main direction only, as a dpad
    bool up = !across && sy > kDpadAt, down = !across && sy < -kDpadAt;
    bool left = across && sx < -kDpadAt, right = across && sx > kDpadAt;
    if (g_in_play) {
        if (!g_snap_held && across && std::fabs(sx) > kSnapAt) {
            // yaw is positive left
            g_snap.store(g_snap.load() + (sx > 0 ? -kSnapDegrees : kSnapDegrees));
            g_snap_held = true;
        }
        if (std::fabs(sx) < kSnapRelease) g_snap_held = false;
        left = right = false;
        // the right grip held: the stick's up and down are the next and the last weapon (the dpad's right, left),
        // not the firing mode and the health pack
        bool held = g_grip[1] > 0.5f;
        if (held) {
            if (up || down) g_grip_switched = true;
            if (up) right = true;
            if (down) left = true;
            up = down = false;
        }
        // on a gun with a launcher under it (SetGripFires) the right grip let go, the stick unused, fires it: the
        // left trigger for a few of the game's reads. On letting go, so a hold to change weapons fires nothing
        if (!held && g_grip_was_held && !g_grip_switched && g_grip_fires.load(std::memory_order_relaxed))
            g_grip_pulse = kGripPulse;
        if (!held) g_grip_switched = false;
        g_grip_was_held = held;
        if (g_grip_pulse > 0) {
            g_grip_pulse--;
            p.analog[6] = 0xFF;
        }
        p.rx = p.ry = 0;
    }
    p.buttons |= (up ? 1 : 0) | (down ? 2 : 0) | (left ? 4 : 0) | (right ? 8 : 0);
}

float TakeSnap() { return g_snap.exchange(0.0f); }

void SetGunBack(float metres) { g_gun_back.store(metres, std::memory_order_relaxed); }

void SetGunRest(float share) { g_gun_rest.store(share, std::memory_order_relaxed); }

void SetGunSide(float metres) { g_gun_side.store(metres, std::memory_order_relaxed); }

bool GunTurned() {
    for (const auto& t : g_gun_turn)
        if (t.load(std::memory_order_relaxed) != 0) return true;
    return false;
}

void SetGunTurn(float pitch, float yaw, float roll) {
    g_gun_turn[0].store(pitch, std::memory_order_relaxed);
    g_gun_turn[1].store(yaw, std::memory_order_relaxed);
    g_gun_turn[2].store(roll, std::memory_order_relaxed);
}

void SetGripFires(bool on) { g_grip_fires.store(on, std::memory_order_relaxed); }

void SetTwoHanded(bool on) { g_two_handed.store(on, std::memory_order_relaxed); }

bool UiPad(input::Pad& out) {
    std::lock_guard lock(g_input_lock);
    if (!g_focused) return false;
    out = g_pad;
    return true;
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
VkExtent2D EyeExtent() { return {}; }
void EyeSizes(uint32_t& recommended_w, uint32_t& recommended_h, uint32_t& percent) {
    recommended_w = recommended_h = 0;
    percent = 100;
}
uint32_t EyeImageCount(int) { return 0; }
VkImage EyeImage(int, uint32_t) { return VK_NULL_HANDLE; }
void RenderSize(uint32_t& w, uint32_t& h) { w = h = 0; }
Frame BeginFrame() { return {}; }
void EndFrame() {}
bool StereoFrame() { return false; }
bool EyeCamera(const float*, float*, float*) { return false; }
void SetAimZoom(float) {}
float EyeZoom() { return 1; }
bool EyeTangents(float&, float&, float&, float&) { return false; }
bool Aim(float&, float&) { return false; }
void GunPass(bool) {}
bool GunMatrix(bool, float*) { return false; }
void SetGunBack(float) {}
void SetGunTurn(float, float, float) {}
void SetGunRest(float) {}
void SetGunSide(float) {}
bool GunTurned() { return false; }
void SetGripFires(bool) {}
void SetTwoHanded(bool) {}
void AimUsed(float, float) {}
bool GunWorld(const float*, float*) { return false; }
bool HandCamera(float*) { return false; }
bool DrawnBases(float (*)[3], float (*)[3]) { return false; }
bool HandAngles(float&, float&) { return false; }
bool HandBasis(float (*)[3]) { return false; }
bool HandOnHead(float (*)[3]) { return false; }
void DrawnHead(bool, float, float) {}
float TakeSnap() { return 0; }
bool UiPad(input::Pad&) { return false; }
bool InPlay() { return false; }
void Merge(int, input::Pad&) {}
void Rumble(int, uint16_t, uint16_t) {}
}  // namespace xr

#endif
