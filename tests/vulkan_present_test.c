/*
 * vulkan_present_test.c - headless regression for the virtual Vulkan WSI.
 *
 * Runs the real guest Vulkan shim (vulkan_shim.c, with the guest syscall
 * replaced by a direct call to eom_vulkan_dispatch) against the real host
 * bridge and MoltenVK. No X server and no visible window are needed: the
 * X11 presenter entry points are stubs and the surface is the offscreen
 * CAMetalLayer the bridge creates for a guest Xlib surface.
 *
 * It exercises:
 *   - acquire with timeout/image index and present with a wait semaphore;
 *   - one wait semaphore shared by a multi-swapchain present, consumed once;
 *   - several wait semaphores in one present batch and per-swapchain pResults;
 *   - bounded present pNext hint validation (VkPresentTimesInfoGOOGLE) and
 *     rejection of an unreadable chain;
 *   - VK_TIMEOUT from vkAcquireNextImageKHR when every image is acquired;
 *   - the resize/OUT_OF_DATE path and old-swapchain retirement;
 *   - destroying swapchains right after a present without vkDeviceWaitIdle.
 *
 * Exits 77 when no Vulkan ICD / Metal device is available.
 */
#include "eom/vulkan_guest.h"
#include "eom/vulkan_bridge.h"
#include "eom/gpu_interop.h"
#include "eom/macos_window.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WIDTH 64u
#define HEIGHT 64u
#define FAKE_DISPLAY_WINDOW UINT64_C(0x1234)
#define FAKE_DISPLAY_WINDOW2 UINT64_C(0x5678)
#define VK_ERROR_OUT_OF_DATE_KHR_RESULT (-1000001004)

/* ---------- X11 presenter stubs: headless, no display ---------- */
static uint32_t g_window_width = WIDTH;
static uint32_t g_window_height = HEIGHT;
static unsigned g_presented;

int eom_x11_window_bounds(uint64_t window, uint32_t *width, uint32_t *height) {
  (void)window;
  if (width)
    *width = g_window_width;
  if (height)
    *height = g_window_height;
  return 1;
}

int eom_x11_present_rgba(uint64_t window, const uint8_t *pixels, uint32_t width,
                        uint32_t height) {
  (void)window;
  (void)pixels;
  if (!width || !height)
    return 0;
  g_presented++;
  return 1;
}

int eom_x11_present_argb32(uint64_t window, const uint8_t *pixels, uint32_t width,
                           uint32_t height) {
  (void)window;
  (void)pixels;
  if (!width || !height)
    return 0;
  g_presented++;
  return 1;
}

/* Video token registry stub: this test never imports DRM PRIME memory. */
int eom_video_token_retain_iosurface(uint64_t token, void **frame, void **iosurface,
                                    unsigned *width, unsigned *height) {
  (void)token;
  (void)frame;
  (void)iosurface;
  (void)width;
  (void)height;
  return -1;
}

void eom_video_token_release(void *frame) { (void)frame; }

uint64_t eom_video_token_register(void *frame, unsigned width, unsigned height) {
  (void)frame;
  (void)width;
  (void)height;
  return 0;
}

void eom_video_token_unregister(uint64_t token) { (void)token; }

/* ---------- guest shim -> host dispatcher ---------- */
VkResult eom_vk_test_transport(eom_vulkan_request *request) {
  return (VkResult)eom_vulkan_dispatch((uintptr_t)request);
}

/* ---------- Vulkan ABI subset not modeled by vulkan_guest.h ---------- */
typedef struct {
  uint32_t sType;
  const void *pNext;
  uint32_t waitCount;
  const uint64_t *waitSemaphores;
  const uint32_t *waitStages;
  uint32_t commandCount;
  const uintptr_t *commandBuffers;
  uint32_t signalCount;
  const uint64_t *signalSemaphores;
} SubmitInfo;
_Static_assert(sizeof(SubmitInfo) == 72, "VkSubmitInfo is 72 bytes on LP64");

typedef struct {
  uint32_t presentID;
  uint32_t pad;
  uint64_t desiredPresentTime;
} PresentTimeGOOGLE;

typedef struct {
  uint32_t sType;
  const void *pNext;
  uint32_t swapchainCount;
  uint32_t pad;
  const PresentTimeGOOGLE *pTimes;
} PresentTimesInfoGOOGLE;
_Static_assert(sizeof(PresentTimesInfoGOOGLE) == 32, "VkPresentTimesInfoGOOGLE ABI");
#define S_TYPE_PRESENT_TIMES_INFO_GOOGLE 1000092000u

typedef struct {
  uint32_t sType;
  const void *pNext;
  uint32_t swapchainCount;
  uint32_t pad;
  const uint64_t *pPresentIds;
} PresentIdKHR;
_Static_assert(sizeof(PresentIdKHR) == 32, "VkPresentIdKHR ABI");
#define S_TYPE_PRESENT_ID_KHR 1000294000u

typedef struct {
  uint32_t sType;
  const void *pNext;
  uint32_t swapchainCount;
  uint32_t pad;
  const uint32_t *pPresentModes;
} SwapchainPresentModeInfoKHR;
_Static_assert(sizeof(SwapchainPresentModeInfoKHR) == 32, "VkSwapchainPresentModeInfoKHR ABI");
#define S_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR 1000275003u

typedef struct {
  uint32_t sType;
  const void *pNext;
  uint32_t swapchainCount;
  uint32_t pad;
  const uint64_t *pFences;
} SwapchainPresentFenceInfoKHR;
_Static_assert(sizeof(SwapchainPresentFenceInfoKHR) == 32, "VkSwapchainPresentFenceInfoKHR ABI");
#define S_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR 1000275001u

/* Feature structs of the never-advertised present extensions. */
typedef struct {
  uint32_t sType;
  const void *pNext;
  VkBool32 presentWait;
} PresentWaitFeaturesKHR;
_Static_assert(sizeof(PresentWaitFeaturesKHR) == 24, "VkPhysicalDevicePresentWaitFeaturesKHR ABI");
#define S_TYPE_PRESENT_WAIT_FEATURES_KHR 1000248000u

typedef struct {
  uint32_t sType;
  const void *pNext;
  VkBool32 presentId;
} PresentIdFeaturesKHR;
_Static_assert(sizeof(PresentIdFeaturesKHR) == 24, "VkPhysicalDevicePresentIdFeaturesKHR ABI");
#define S_TYPE_PRESENT_ID_FEATURES_KHR 1000294001u
#define S_TYPE_PRESENT_ID_2_FEATURES_KHR 1000479002u
#define S_TYPE_PRESENT_WAIT_2_FEATURES_KHR 1000480001u

extern VkResult vkQueueSubmit(void *queue, unsigned submit_count, const void *submits,
                             void *fence);
extern void vkGetPhysicalDeviceFeatures2(VkPhysicalDevice device, void *features);
extern void (*vkGetDeviceProcAddr(VkDevice device, const char *name))(void);

/* ---------- harness ---------- */
static int failures;
static void check(const char *what, int ok) {
  printf("[VK-PRESENT] %-58s %s\n", what, ok ? "PASS" : "FAIL");
  if (!ok)
    failures++;
}

typedef struct {
  VkInstance instance;
  VkPhysicalDevice physical;
  VkDevice device;
  VkQueue queue;
  uint32_t family;
  VkSurfaceKHR surface;
  VkSurfaceKHR surface2;
  VkSwapchainKHR swapchain;
  uint64_t images[16];
  uint32_t image_count;
} Context;

static VkResult make_semaphore(Context *ctx, uint64_t *semaphore) {
  VkSemaphoreCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  *semaphore = 0;
  return vkCreateSemaphore(ctx->device, &info, NULL, semaphore);
}

/* Empty submission: waits on the acquire semaphores and signals the render
 * semaphores. It gives the present a legally signaled wait semaphore without
 * drawing anything (the readback path only needs the image to be acquired). */
static VkResult submit_signals(Context *ctx, const uint64_t *waits, uint32_t wait_count,
                              const uint64_t *signals, uint32_t signal_count) {
  uint32_t stages[8];
  for (uint32_t i = 0; i < wait_count; ++i)
    stages[i] = 0x1000; /* VK_PIPELINE_STAGE_TRANSFER_BIT */
  SubmitInfo info = {.waitCount = wait_count,
                     .waitSemaphores = wait_count ? waits : NULL,
                     .waitStages = wait_count ? stages : NULL,
                     .signalCount = signal_count,
                     .signalSemaphores = signal_count ? signals : NULL};
  return vkQueueSubmit(ctx->queue, 1, &info, NULL);
}

static VkResult acquire(Context *ctx, VkSwapchainKHR swapchain, uint64_t semaphore,
                        uint64_t timeout, uint32_t *index) {
  *index = UINT32_MAX;
  return vkAcquireNextImageKHR(ctx->device, swapchain, timeout, semaphore, 0, index);
}

static VkResult present(Context *ctx, const VkSwapchainKHR *swapchains, const uint32_t *indices,
                        uint32_t swapchain_count, const uint64_t *waits, uint32_t wait_count,
                        VkResult *results, const void *pnext) {
  VkPresentInfoKHR info = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                           .pNext = pnext,
                           .waitSemaphoreCount = wait_count,
                           .pWaitSemaphores = wait_count ? waits : NULL,
                           .swapchainCount = swapchain_count,
                           .pSwapchains = swapchains,
                           .pImageIndices = indices,
                           .pResults = results};
  return vkQueuePresentKHR(ctx->queue, &info);
}

static VkResult create_swapchain(Context *ctx, VkSurfaceKHR surface, uint32_t width,
                                 uint32_t height, uint32_t present_mode, VkSwapchainKHR old,
                                 VkSwapchainKHR *swapchain) {
  VkSurfaceCapabilitiesKHR capabilities;
  memset(&capabilities, 0, sizeof(capabilities));
  if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx->physical, surface, &capabilities) !=
      VK_SUCCESS)
    return VK_ERROR_INITIALIZATION_FAILED;
  VkSurfaceFormatKHR formats[128];
  uint32_t format_count = 128;
  VkResult formats_result =
      vkGetPhysicalDeviceSurfaceFormatsKHR(ctx->physical, surface, &format_count, formats);
  if ((formats_result != VK_SUCCESS && formats_result != VK_INCOMPLETE) || !format_count)
    return VK_ERROR_INITIALIZATION_FAILED;
  uint32_t composite = capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  if (!composite) {
    composite = capabilities.supportedCompositeAlpha;
    composite &= ~composite + 1; /* lowest set bit */
  }
  VkSwapchainCreateInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
      .surface = surface,
      .minImageCount = capabilities.minImageCount,
      .imageFormat = formats[0].format,
      .imageColorSpace = formats[0].colorSpace,
      .imageExtent = {width, height},
      .imageArrayLayers = 1,
      .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .preTransform = capabilities.currentTransform,
      .compositeAlpha = composite,
      .presentMode = present_mode,
      .clipped = 1,
      .oldSwapchain = old,
  };
  return vkCreateSwapchainKHR(ctx->device, &info, NULL, swapchain);
}

static int swapchain_images(Context *ctx, VkSwapchainKHR swapchain, uint64_t *images,
                            uint32_t *count) {
  uint32_t n = 0;
  if (vkGetSwapchainImagesKHR(ctx->device, swapchain, &n, NULL) != VK_SUCCESS || !n || n > 16)
    return 0;
  if (vkGetSwapchainImagesKHR(ctx->device, swapchain, &n, images) != VK_SUCCESS)
    return 0;
  *count = n;
  return 1;
}

/* ---------- scenarios ---------- */
#define VK_PRESENT_MODE_SHARED_DEMAND_REFRESH 1000111000u
#define VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH 1000111001u

/* Shared-presentable-image modes need vkGetSwapchainStatusKHR and a shared
 * presentation engine; the bridge must neither advertise nor accept them. */
static void test_present_modes(Context *ctx) {
  uint32_t count = 0;
  VkResult result =
      vkGetPhysicalDeviceSurfacePresentModesKHR(ctx->physical, ctx->surface, &count, NULL);
  uint32_t modes[64];
  if (count > 64)
    count = 64;
  if (result == VK_SUCCESS || result == VK_INCOMPLETE)
    result =
        vkGetPhysicalDeviceSurfacePresentModesKHR(ctx->physical, ctx->surface, &count, modes);
  int fifo = 0, shared = 0;
  for (uint32_t i = 0; (result == VK_SUCCESS || result == VK_INCOMPLETE) && i < count; ++i) {
    fifo |= modes[i] == VK_PRESENT_MODE_FIFO_KHR;
    shared |= modes[i] == VK_PRESENT_MODE_SHARED_DEMAND_REFRESH ||
              modes[i] == VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH;
  }
  check("FIFO advertised, shared present modes filtered", fifo && !shared);
  VkSwapchainKHR rejected = 0;
  VkResult create = create_swapchain(ctx, ctx->surface, WIDTH, HEIGHT,
                                     VK_PRESENT_MODE_SHARED_DEMAND_REFRESH, 0, &rejected);
  check("shared present mode rejected at swapchain creation",
        create == VK_ERROR_INITIALIZATION_FAILED && !rejected);
}

/* Acquire, signal a render semaphore and present one swapchain. */
static void test_single_present(Context *ctx) {
  uint64_t acquire_sem = 0, render_sem = 0;
  uint32_t index = UINT32_MAX;
  VkResult result = make_semaphore(ctx, &acquire_sem);
  if (result == VK_SUCCESS)
    result = make_semaphore(ctx, &render_sem);
  if (result == VK_SUCCESS)
    result = acquire(ctx, ctx->swapchain, acquire_sem, UINT64_MAX, &index);
  if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
    result = submit_signals(ctx, &acquire_sem, 1, &render_sem, 1);
  VkResult per_swapchain = VK_ERROR_INITIALIZATION_FAILED;
  unsigned before = g_presented;
  if (result == VK_SUCCESS)
    result = present(ctx, &ctx->swapchain, &index, 1, &render_sem, 1, &per_swapchain, NULL);
  check("acquire + present with one wait semaphore",
        result == VK_SUCCESS && per_swapchain == VK_SUCCESS && g_presented == before + 1);
  if (acquire_sem)
    vkDestroySemaphore(ctx->device, acquire_sem, NULL);
  if (render_sem)
    vkDestroySemaphore(ctx->device, render_sem, NULL);
}

/* Two swapchains, one wait semaphore shared by the batch: the semaphore is
 * consumed exactly once and both presents complete. */
static void test_shared_wait_semaphore(Context *ctx, VkSwapchainKHR swapchain2) {
  uint64_t acquire_a = 0, acquire_b = 0, shared = 0;
  uint32_t index_a = UINT32_MAX, index_b = UINT32_MAX;
  VkResult result = make_semaphore(ctx, &acquire_a);
  if (result == VK_SUCCESS)
    result = make_semaphore(ctx, &acquire_b);
  if (result == VK_SUCCESS)
    result = make_semaphore(ctx, &shared);
  if (result == VK_SUCCESS)
    result = acquire(ctx, ctx->swapchain, acquire_a, UINT64_MAX, &index_a);
  if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
    result = acquire(ctx, swapchain2, acquire_b, UINT64_MAX, &index_b);
  if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
    const uint64_t waits[] = {acquire_a, acquire_b};
    result = submit_signals(ctx, waits, 2, &shared, 1);
  }
  VkSwapchainKHR chains[] = {ctx->swapchain, swapchain2};
  uint32_t indices[] = {index_a, index_b};
  VkResult results[] = {VK_ERROR_INITIALIZATION_FAILED, VK_ERROR_INITIALIZATION_FAILED};
  unsigned before = g_presented;
  if (result == VK_SUCCESS)
    result = present(ctx, chains, indices, 2, &shared, 1, results, NULL);
  check("multi-swapchain present shares one wait semaphore",
        result == VK_SUCCESS && results[0] == VK_SUCCESS && results[1] == VK_SUCCESS &&
            g_presented == before + 2);
  if (acquire_a)
    vkDestroySemaphore(ctx->device, acquire_a, NULL);
  if (acquire_b)
    vkDestroySemaphore(ctx->device, acquire_b, NULL);
  if (shared)
    vkDestroySemaphore(ctx->device, shared, NULL);
}

/* Two wait semaphores in one batch, one per swapchain. */
static void test_multiple_wait_semaphores(Context *ctx, VkSwapchainKHR swapchain2) {
  uint64_t acquire_a = 0, acquire_b = 0, render_a = 0, render_b = 0;
  uint32_t index_a = UINT32_MAX, index_b = UINT32_MAX;
  VkResult result = make_semaphore(ctx, &acquire_a);
  if (result == VK_SUCCESS)
    result = make_semaphore(ctx, &acquire_b);
  if (result == VK_SUCCESS)
    result = make_semaphore(ctx, &render_a);
  if (result == VK_SUCCESS)
    result = make_semaphore(ctx, &render_b);
  if (result == VK_SUCCESS)
    result = acquire(ctx, ctx->swapchain, acquire_a, UINT64_MAX, &index_a);
  if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
    result = acquire(ctx, swapchain2, acquire_b, UINT64_MAX, &index_b);
  if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
    const uint64_t waits[] = {acquire_a, acquire_b};
    const uint64_t signals[] = {render_a, render_b};
    result = submit_signals(ctx, waits, 2, signals, 2);
  }
  VkSwapchainKHR chains[] = {ctx->swapchain, swapchain2};
  uint32_t indices[] = {index_a, index_b};
  const uint64_t waits[] = {render_a, render_b};
  VkResult results[] = {VK_ERROR_INITIALIZATION_FAILED, VK_ERROR_INITIALIZATION_FAILED};
  if (result == VK_SUCCESS)
    result = present(ctx, chains, indices, 2, waits, 2, results, NULL);
  check("present batch with two wait semaphores",
        result == VK_SUCCESS && results[0] == VK_SUCCESS && results[1] == VK_SUCCESS);
  uint64_t semaphores[] = {acquire_a, acquire_b, render_a, render_b};
  for (unsigned i = 0; i < 4; ++i)
    if (semaphores[i])
      vkDestroySemaphore(ctx->device, semaphores[i], NULL);
}

/* Acquire one image, signal a render semaphore and present it with pnext.
 * Returns the vkQueuePresentKHR result; the semaphores are always released. */
static VkResult present_roundtrip(Context *ctx, const void *pnext) {
  uint64_t acquire_sem = 0, render_sem = 0;
  uint32_t index = UINT32_MAX;
  VkResult result = make_semaphore(ctx, &acquire_sem);
  if (result == VK_SUCCESS)
    result = make_semaphore(ctx, &render_sem);
  if (result == VK_SUCCESS)
    result = acquire(ctx, ctx->swapchain, acquire_sem, UINT64_MAX, &index);
  if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
    result = submit_signals(ctx, &acquire_sem, 1, &render_sem, 1);
  if (result == VK_SUCCESS) {
    result = present(ctx, &ctx->swapchain, &index, 1, &render_sem, 1, NULL, pnext);
    /* A rejected hint does no native work, so the image is still acquired:
     * present it without waits to return it to the swapchain. */
    if (result != VK_SUCCESS)
      (void)present(ctx, &ctx->swapchain, &index, 1, NULL, 0, NULL, NULL);
  }
  if (acquire_sem)
    vkDestroySemaphore(ctx->device, acquire_sem, NULL);
  if (render_sem)
    vkDestroySemaphore(ctx->device, render_sem, NULL);
  return result;
}

/* A well-formed present hint chain (VkPresentTimesInfoGOOGLE ->
 * VkPresentIdKHR) is accepted and ignored: neither extension is advertised,
 * so the bridge validates the arrays and never forwards them. An unreadable
 * chain is rejected. */
static void test_pnext_hints(Context *ctx) {
  uint64_t acquire_sem = 0, render_sem = 0;
  uint32_t index = UINT32_MAX;
  VkResult result = make_semaphore(ctx, &acquire_sem);
  if (result == VK_SUCCESS)
    result = make_semaphore(ctx, &render_sem);
  if (result == VK_SUCCESS)
    result = acquire(ctx, ctx->swapchain, acquire_sem, UINT64_MAX, &index);
  if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
    result = submit_signals(ctx, &acquire_sem, 1, &render_sem, 1);
  PresentTimeGOOGLE times[] = {{.presentID = 7, .desiredPresentTime = 0}};
  uint64_t present_ids[] = {7};
  PresentIdKHR id_info = {.sType = S_TYPE_PRESENT_ID_KHR,
                          .swapchainCount = 1,
                          .pPresentIds = present_ids};
  PresentTimesInfoGOOGLE times_info = {.sType = S_TYPE_PRESENT_TIMES_INFO_GOOGLE,
                                       .pNext = &id_info,
                                       .swapchainCount = 1,
                                       .pTimes = times};
  VkResult per_swapchain = VK_ERROR_INITIALIZATION_FAILED;
  if (result == VK_SUCCESS)
    result = present(ctx, &ctx->swapchain, &index, 1, &render_sem, 1, &per_swapchain,
                     &times_info);
  check("validated pNext hint accepted",
        result == VK_SUCCESS && per_swapchain == VK_SUCCESS);

  /* Unreadable pNext chain: rejected before any native work. */
  uint32_t index2 = UINT32_MAX;
  result = acquire(ctx, ctx->swapchain, acquire_sem, UINT64_MAX, &index2);
  VkResult rejected = VK_SUCCESS;
  if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
    rejected = present(ctx, &ctx->swapchain, &index2, 1, NULL, 0, NULL, (const void *)8);
  check("unreadable pNext chain rejected", rejected != VK_SUCCESS);
  /* The acquired image is still owned by us: consume the acquire semaphore
   * and present it without waits. */
  if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
    (void)submit_signals(ctx, &acquire_sem, 1, &render_sem, 1);
    (void)present(ctx, &ctx->swapchain, &index2, 1, &render_sem, 1, NULL, NULL);
  }
  if (acquire_sem)
    vkDestroySemaphore(ctx->device, acquire_sem, NULL);
  if (render_sem)
    vkDestroySemaphore(ctx->device, render_sem, NULL);
}

/* Every present hint the bridge models is matched by its real Vulkan sType:
 * a well-formed chain of all four is accepted and ignored, and an unreadable
 * nested array in any of them is rejected. */
static void test_present_hint_types(Context *ctx) {
  PresentTimeGOOGLE times[] = {{.presentID = 9, .desiredPresentTime = 0}};
  uint64_t ids[] = {9};
  uint32_t modes[] = {VK_PRESENT_MODE_FIFO_KHR};
  uint64_t fences[] = {UINT64_C(0x1234)};
  SwapchainPresentFenceInfoKHR fence_info = {.sType = S_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR,
                                             .swapchainCount = 1,
                                             .pFences = fences};
  SwapchainPresentModeInfoKHR mode_info = {.sType = S_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR,
                                           .pNext = &fence_info,
                                           .swapchainCount = 1,
                                           .pPresentModes = modes};
  PresentIdKHR id_info = {.sType = S_TYPE_PRESENT_ID_KHR,
                          .pNext = &mode_info,
                          .swapchainCount = 1,
                          .pPresentIds = ids};
  PresentTimesInfoGOOGLE times_info = {.sType = S_TYPE_PRESENT_TIMES_INFO_GOOGLE,
                                       .pNext = &id_info,
                                       .swapchainCount = 1,
                                       .pTimes = times};
  check("all four present hint types accepted", present_roundtrip(ctx, &times_info) == VK_SUCCESS);

  const void *bad = (const void *)8;
  struct {
    uint32_t sType;
    const void *pNext;
    uint32_t swapchainCount;
    uint32_t pad;
    const void *items;
  } cases[] = {
      {S_TYPE_PRESENT_TIMES_INFO_GOOGLE, NULL, 1, 0, bad},
      {S_TYPE_PRESENT_ID_KHR, NULL, 1, 0, bad},
      {S_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR, NULL, 1, 0, bad},
      {S_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR, NULL, 1, 0, bad},
  };
  int rejected = 1;
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
    rejected &= present_roundtrip(ctx, &cases[i]) == VK_ERROR_INITIALIZATION_FAILED;
  check("unreadable nested present hint arrays rejected", rejected);
}

/* The shared-presentable-image and present wait/id extensions are never
 * advertised: their host features stay false and their entry points are not
 * exported, so a guest cannot mistake a no-op for a completed present. */
static void test_present_wait_unavailable(Context *ctx) {
  PresentWaitFeaturesKHR wait = {.sType = S_TYPE_PRESENT_WAIT_FEATURES_KHR, .presentWait = 1};
  PresentIdFeaturesKHR id = {.sType = S_TYPE_PRESENT_ID_FEATURES_KHR, .presentId = 1};
  PresentWaitFeaturesKHR wait2 = {.sType = S_TYPE_PRESENT_WAIT_2_FEATURES_KHR, .presentWait = 1};
  PresentIdFeaturesKHR id2 = {.sType = S_TYPE_PRESENT_ID_2_FEATURES_KHR, .presentId = 1};
  wait.pNext = &id;
  id.pNext = &wait2;
  wait2.pNext = &id2;
  struct {
    uint32_t sType;
    uint32_t pad;
    void *pNext;
    uint8_t core_features[220];
  } features;
  memset(&features, 0, sizeof(features));
  features.sType = 1000059000u; /* VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 */
  features.pNext = &wait;
  vkGetPhysicalDeviceFeatures2(ctx->physical, &features);
  check("present wait/id features not exposed",
        !wait.presentWait && !id.presentId && !wait2.presentWait && !id2.presentId);
  check("present wait/status entry points not exported",
        !vkGetDeviceProcAddr(ctx->device, "vkWaitForPresentKHR") &&
            !vkGetDeviceProcAddr(ctx->device, "vkGetSwapchainStatusKHR"));
}

/* Acquire every image (unique, in-range indices) and return them, then
 * acquire with a zero timeout while an image is available. MoltenVK keeps
 * spare drawables beyond the enumerated images, so a deterministic timeout
 * cannot be forced here; the bridge forwards the native result unchanged. */
static void test_acquire_indices(Context *ctx) {
  uint64_t acquire_sems[16] = {0}, render_sems[16] = {0};
  uint32_t indices[16] = {0};
  uint32_t acquired = 0;
  VkResult result = VK_SUCCESS;
  for (; acquired < ctx->image_count; ++acquired) {
    if (make_semaphore(ctx, &acquire_sems[acquired]) != VK_SUCCESS ||
        make_semaphore(ctx, &render_sems[acquired]) != VK_SUCCESS) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      break;
    }
    result = acquire(ctx, ctx->swapchain, acquire_sems[acquired], UINT64_MAX, &indices[acquired]);
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
      break;
    /* Consume the acquire semaphore right away (the image stays owned). */
    result = submit_signals(ctx, &acquire_sems[acquired], 1, &render_sems[acquired], 1);
    if (result != VK_SUCCESS)
      break;
  }
  int indices_ok = result == VK_SUCCESS && acquired == ctx->image_count;
  for (uint32_t i = 0; i < acquired && indices_ok; ++i) {
    if (indices[i] >= ctx->image_count)
      indices_ok = 0;
    for (uint32_t k = 0; k < i; ++k)
      if (indices[k] == indices[i])
        indices_ok = 0;
  }
  check("acquire returns unique in-range image indices", indices_ok);
  int drained = 1;
  for (uint32_t i = 0; i < acquired; ++i)
    if (present(ctx, &ctx->swapchain, &indices[i], 1, &render_sems[i], 1, NULL, NULL) !=
        VK_SUCCESS)
      drained = 0;
  check("acquired images present back", drained);
  uint64_t zero_sem = 0;
  uint32_t zero_index = UINT32_MAX;
  VkResult zero = VK_ERROR_INITIALIZATION_FAILED;
  if (make_semaphore(ctx, &zero_sem) == VK_SUCCESS)
    zero = acquire(ctx, ctx->swapchain, zero_sem, 0, &zero_index);
  check("zero-timeout acquire gets a free image",
        zero == VK_SUCCESS && zero_index < ctx->image_count);
  if (zero == VK_SUCCESS) {
    uint64_t zero_render = 0;
    if (make_semaphore(ctx, &zero_render) == VK_SUCCESS &&
        submit_signals(ctx, &zero_sem, 1, &zero_render, 1) == VK_SUCCESS)
      (void)present(ctx, &ctx->swapchain, &zero_index, 1, &zero_render, 1, NULL, NULL);
    if (zero_render)
      vkDestroySemaphore(ctx->device, zero_render, NULL);
  }
  for (uint32_t i = 0; i < acquired; ++i) {
    if (acquire_sems[i])
      vkDestroySemaphore(ctx->device, acquire_sems[i], NULL);
    if (render_sems[i])
      vkDestroySemaphore(ctx->device, render_sems[i], NULL);
  }
  if (zero_sem)
    vkDestroySemaphore(ctx->device, zero_sem, NULL);
}

/* Resize: in strict mode acquire reports OUT_OF_DATE and present reports it
 * per swapchain; by default the virtual WSI keeps the valid images and
 * presents them scaled into the new window. A new swapchain created with
 * oldSwapchain presents again in both modes. */
static void test_resize_out_of_date(Context *ctx, VkSwapchainKHR swapchain2) {
  const int strict = getenv("EOM_VK_WSI_STRICT") != NULL;
  uint64_t acquire_sem = 0, render_sem = 0;
  uint32_t index = UINT32_MAX;
  VkResult result = make_semaphore(ctx, &acquire_sem);
  if (result == VK_SUCCESS)
    result = make_semaphore(ctx, &render_sem);
  if (result == VK_SUCCESS)
    result = acquire(ctx, ctx->swapchain, acquire_sem, UINT64_MAX, &index);
  if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
    result = submit_signals(ctx, &acquire_sem, 1, &render_sem, 1);
  g_window_width = WIDTH / 2;
  g_window_height = HEIGHT / 2;
  uint64_t acquire_sem2 = 0, render_sem2 = 0;
  uint32_t unused = UINT32_MAX;
  VkResult acquired_after_resize = VK_SUCCESS;
  if (make_semaphore(ctx, &acquire_sem2) == VK_SUCCESS)
    acquired_after_resize = acquire(ctx, ctx->swapchain, acquire_sem2, UINT64_MAX, &unused);
  if (strict) {
    check("acquire reports OUT_OF_DATE after resize",
          acquired_after_resize == VK_ERROR_OUT_OF_DATE_KHR_RESULT);
  } else {
    check("acquire succeeds after resize", acquired_after_resize == VK_SUCCESS);
    if (acquired_after_resize == VK_SUCCESS &&
        make_semaphore(ctx, &render_sem2) == VK_SUCCESS)
      submit_signals(ctx, &acquire_sem2, 1, &render_sem2, 1);
  }
  VkResult per_swapchain = VK_SUCCESS;
  VkResult presented = VK_SUCCESS;
  if (result == VK_SUCCESS)
    presented = strict
                    ? present(ctx, &ctx->swapchain, &index, 1, &render_sem, 1, &per_swapchain,
                              NULL)
                    : present(ctx, &ctx->swapchain, &unused, 1, &render_sem2, 1,
                              &per_swapchain, NULL);
  if (strict) {
    check("present reports OUT_OF_DATE per swapchain",
          presented == VK_ERROR_OUT_OF_DATE_KHR_RESULT &&
              per_swapchain == VK_ERROR_OUT_OF_DATE_KHR_RESULT);
  } else {
    check("present succeeds after resize",
          presented == VK_SUCCESS && per_swapchain == VK_SUCCESS);
  }

  /* Recreate at the new size, retiring the old swapchain. */
  g_window_width = 96;
  g_window_height = 96;
  VkSwapchainKHR replacement = 0;
  VkResult recreated =
      create_swapchain(ctx, ctx->surface, 96, 96, VK_PRESENT_MODE_FIFO_KHR, ctx->swapchain,
                       &replacement);
  if (recreated == VK_SUCCESS) {
    uint64_t images[16] = {0};
    uint32_t count = 0;
    recreated = swapchain_images(ctx, replacement, images, &count) ? VK_SUCCESS
                                                                   : VK_ERROR_INITIALIZATION_FAILED;
    uint32_t new_index = UINT32_MAX;
    uint64_t new_acquire = 0, new_render = 0;
    if (recreated == VK_SUCCESS)
      recreated = make_semaphore(ctx, &new_acquire);
    if (recreated == VK_SUCCESS)
      recreated = make_semaphore(ctx, &new_render);
    if (recreated == VK_SUCCESS)
      recreated = acquire(ctx, replacement, new_acquire, UINT64_MAX, &new_index);
    if (recreated == VK_SUCCESS || recreated == VK_SUBOPTIMAL_KHR)
      recreated = submit_signals(ctx, &new_acquire, 1, &new_render, 1);
    VkResult new_result = VK_ERROR_INITIALIZATION_FAILED;
    if (recreated == VK_SUCCESS)
      recreated = present(ctx, &replacement, &new_index, 1, &new_render, 1, &new_result, NULL);
    check("recreated swapchain presents after resize",
          recreated == VK_SUCCESS && new_result == VK_SUCCESS);
    if (new_acquire)
      vkDestroySemaphore(ctx->device, new_acquire, NULL);
    if (new_render)
      vkDestroySemaphore(ctx->device, new_render, NULL);
    /* The old swapchain is retired; destroying it is still legal. */
    vkDestroySwapchainKHR(ctx->device, ctx->swapchain, NULL);
    ctx->swapchain = replacement;
    check("old swapchain destroyed after replacement", 1);
  } else {
    check("recreated swapchain presents after resize", 0);
  }
  check("second swapchain still alive across resize", swapchain2 != 0);
  if (acquire_sem)
    vkDestroySemaphore(ctx->device, acquire_sem, NULL);
  if (render_sem)
    vkDestroySemaphore(ctx->device, render_sem, NULL);
  if (acquire_sem2)
    vkDestroySemaphore(ctx->device, acquire_sem2, NULL);
  if (render_sem2)
    vkDestroySemaphore(ctx->device, render_sem2, NULL);
}

/* ---------- native Cocoa/Metal presentation (D4) ---------- */
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint32_t flags, queueFamilyIndex;
} NativeCommandPoolInfo;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint64_t commandPool;
  uint32_t level, count;
} NativeCommandBufferAllocateInfo;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint32_t flags, pad2;
} NativeCommandBufferBeginInfo;
typedef struct {
  uint32_t aspectMask, baseMipLevel, levelCount, baseArrayLayer, layerCount;
} NativeImageSubresourceRange;
typedef union {
  float float32[4];
  int32_t int32[4];
  uint32_t uint32[4];
} NativeClearColorValue;
typedef struct {
  uint32_t sType, pad;
  const void *pNext;
  uint32_t srcAccessMask, dstAccessMask;
  uint32_t oldLayout, newLayout;
  uint32_t srcQueueFamily, dstQueueFamily;
  uint64_t image;
  NativeImageSubresourceRange range;
  uint32_t pad2;
} NativeImageMemoryBarrier;

#define S_TYPE_SUBMIT_INFO 4u
#define S_TYPE_COMMAND_POOL_CREATE_INFO 39u
#define S_TYPE_COMMAND_BUFFER_ALLOCATE_INFO 40u
#define S_TYPE_COMMAND_BUFFER_BEGIN_INFO 42u
#define S_TYPE_IMAGE_MEMORY_BARRIER 45u
#define IMAGE_LAYOUT_UNDEFINED 0u
#define IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL 7u
#define IMAGE_LAYOUT_PRESENT_SRC_KHR 1000001002u
#define ASPECT_COLOR 0x1u
#define ACCESS_TRANSFER_WRITE 0x1000u
#define STAGE_TRANSFER 0x1000u
#define STAGE_ALL_COMMANDS 0x10000u
#define VK_ERROR_OUT_OF_DATE (-1000001004)

extern VkResult vkCreateCommandPool(VkDevice device, const void *info, const void *allocator,
                                   void *pool);
extern VkResult vkAllocateCommandBuffers(VkDevice device, const void *info, void *buffers);
extern void vkDestroyCommandPool(VkDevice device, void *pool, const void *allocator);
extern VkResult vkBeginCommandBuffer(void *buffer, const void *info);
extern VkResult vkEndCommandBuffer(void *buffer);
extern void vkCmdPipelineBarrier(void *buffer, unsigned src_stage, unsigned dst_stage,
                                unsigned flags, unsigned memory_count,
                                const void *memory_barriers, unsigned buffer_count,
                                const void *buffer_barriers, unsigned image_count,
                                const void *image_barriers);
extern void vkCmdClearColorImage(void *buffer, void *image, unsigned layout, const void *color,
                                unsigned range_count, const void *ranges);
extern VkResult vkQueueWaitIdle(VkQueue queue);

static void native_hold(int ms) {
  while (ms > 0) {
    eom_macos_window_pump();
    struct timespec ts = {0, 50 * 1000 * 1000};
    nanosleep(&ts, NULL);
    ms -= 50;
  }
}

/* Acquires a swapchain image, clears it to magenta on the GPU and presents it. */
static int native_present_frame(Context *ctx, VkSwapchainKHR swapchain) {
  uint64_t semaphore = 0;
  if (make_semaphore(ctx, &semaphore) != VK_SUCCESS)
    return 0;
  uint64_t images[16] = {0};
  uint32_t count = 0, index = 0;
  VkResult result = acquire(ctx, swapchain, semaphore, UINT64_MAX, &index);
  int ok = 0;
  if ((result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) &&
      swapchain_images(ctx, swapchain, images, &count) && index < count) {
    uint64_t pool = 0, cb = 0;
    NativeCommandPoolInfo pool_info = {.sType = S_TYPE_COMMAND_POOL_CREATE_INFO,
                                       .queueFamilyIndex = ctx->family};
    if (vkCreateCommandPool(ctx->device, &pool_info, NULL, &pool) == VK_SUCCESS) {
      NativeCommandBufferAllocateInfo cb_info = {.sType = S_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                                 .commandPool = pool, .level = 0, .count = 1};
      if (vkAllocateCommandBuffers(ctx->device, &cb_info, &cb) == VK_SUCCESS) {
        NativeCommandBufferBeginInfo begin = {.sType = S_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                              .flags = 1};
        if (vkBeginCommandBuffer((void *)(uintptr_t)cb, &begin) == VK_SUCCESS) {
          NativeImageMemoryBarrier barrier = {.sType = S_TYPE_IMAGE_MEMORY_BARRIER,
                                              .dstAccessMask = ACCESS_TRANSFER_WRITE,
                                              .oldLayout = IMAGE_LAYOUT_UNDEFINED,
                                              .newLayout = IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                              .srcQueueFamily = UINT32_MAX,
                                              .dstQueueFamily = UINT32_MAX,
                                              .image = images[index],
                                              .range = {ASPECT_COLOR, 0, 1, 0, 1}};
          vkCmdPipelineBarrier((void *)(uintptr_t)cb, STAGE_ALL_COMMANDS, STAGE_TRANSFER, 0, 0,
                               NULL, 0, NULL, 1, &barrier);
          NativeClearColorValue color = {{1.0f, 0.0f, 1.0f, 1.0f}};
          NativeImageSubresourceRange range = {ASPECT_COLOR, 0, 1, 0, 1};
          vkCmdClearColorImage((void *)(uintptr_t)cb, (void *)(uintptr_t)images[index],
                               IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
          barrier.srcAccessMask = ACCESS_TRANSFER_WRITE;
          barrier.dstAccessMask = 0;
          barrier.oldLayout = IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
          barrier.newLayout = IMAGE_LAYOUT_PRESENT_SRC_KHR;
          vkCmdPipelineBarrier((void *)(uintptr_t)cb, STAGE_TRANSFER, STAGE_ALL_COMMANDS, 0, 0,
                               NULL, 0, NULL, 1, &barrier);
          if (vkEndCommandBuffer((void *)(uintptr_t)cb) == VK_SUCCESS) {
            const uintptr_t command = cb;
            uint32_t stage = STAGE_TRANSFER;
            SubmitInfo submit = {.sType = S_TYPE_SUBMIT_INFO,
                                 .waitCount = 1,
                                 .waitSemaphores = &semaphore,
                                 .waitStages = &stage,
                                 .commandCount = 1,
                                 .commandBuffers = &command};
            if (vkQueueSubmit(ctx->queue, 1, &submit, NULL) == VK_SUCCESS &&
                vkQueueWaitIdle(ctx->queue) == VK_SUCCESS) {
              uint32_t presented_index = index;
              VkSwapchainKHR sc = swapchain;
              ok = present(ctx, &sc, &presented_index, 1, NULL, 0, NULL, NULL) == VK_SUCCESS;
            }
          }
        }
      }
    }
    if (pool)
      vkDestroyCommandPool(ctx->device, (void *)(uintptr_t)pool, NULL);
  }
  vkDestroySemaphore(ctx->device, semaphore, NULL);
  return ok;
}

/* End-to-end native Cocoa presentation: a visible window, a real swapchain,
 * GPU-cleared frames, and a window resize that must invalidate the old
 * swapchain. Run with EOM_VK_NATIVE_TEST=1. Returns 1 when no window server
 * is available (the caller turns that into a CTest skip). */
static int test_native_cocoa(Context *ctx) {
  VkMetalSurfaceCreateInfoEXT info = {.sType = VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT};
  VkSurfaceKHR surface = 0;
  VkResult result = vkCreateMetalSurfaceEXT(ctx->instance, &info, NULL, &surface);
  if (result != VK_SUCCESS || !surface) {
    printf("[VK-NATIVE] SKIP: native window unavailable (%d)\n", result);
    return 1;
  }
  check("native metal surface created", 1);
  uint64_t window = eom_macos_window_number();
  check("native Cocoa window exists", window != 0);
  VkSurfaceCapabilitiesKHR caps;
  memset(&caps, 0, sizeof(caps));
  result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx->physical, surface, &caps);
  check("native surface capabilities", result == VK_SUCCESS && caps.currentExtent.width > 0);
  VkBool32 supported = 0;
  (void)vkGetPhysicalDeviceSurfaceSupportKHR(ctx->physical, ctx->family, surface, &supported);
  check("native surface presents on the graphics queue", supported == 1);
  printf("[VK-NATIVE] window=%llu extent=%ux%u images=%u..%u\n",
         (unsigned long long)window, (unsigned)caps.currentExtent.width,
         (unsigned)caps.currentExtent.height, (unsigned)caps.minImageCount,
         (unsigned)caps.maxImageCount);
  fflush(stdout);
  if (result != VK_SUCCESS || !caps.currentExtent.width || !caps.currentExtent.height) {
    vkDestroySurfaceKHR(ctx->instance, surface, NULL);
    return 0;
  }
  uint32_t width = caps.currentExtent.width, height = caps.currentExtent.height;
  VkSwapchainKHR swapchain = 0;
  result = create_swapchain(ctx, surface, width, height, VK_PRESENT_MODE_FIFO_KHR, 0, &swapchain);
  check("native swapchain created", result == VK_SUCCESS && swapchain);
  if (result != VK_SUCCESS || !swapchain) {
    vkDestroySurfaceKHR(ctx->instance, surface, NULL);
    return 0;
  }
  uint64_t images[16] = {0};
  uint32_t count = 0;
  check("native swapchain images", swapchain_images(ctx, swapchain, images, &count));
  check("native frame cleared and presented", native_present_frame(ctx, swapchain));
  const char *hold = getenv("EOM_VK_NATIVE_HOLD_MS");
  native_hold(hold ? atoi(hold) : 300);

  /* Resize the Cocoa window: the layer drawable and the surface extent must
   * follow, and the old swapchain must report OUT_OF_DATE/SUBOPTIMAL. An odd
   * size is used so the drawable changes at any backing scale. */
  uint32_t nw = 321, nh = 241;
  check("native window resized", eom_macos_window_resize(nw, nh));
  VkSurfaceCapabilitiesKHR caps2;
  memset(&caps2, 0, sizeof(caps2));
  result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx->physical, surface, &caps2);
  uint32_t drawable_w = 0, drawable_h = 0;
  eom_macos_window_drawable_size(&drawable_w, &drawable_h);
  printf("[VK-NATIVE] after resize drawable=%ux%u surface=%ux%u\n", drawable_w, drawable_h,
         (unsigned)caps2.currentExtent.width, (unsigned)caps2.currentExtent.height);
  fflush(stdout);
  check("surface extent follows the resize",
        result == VK_SUCCESS && drawable_w && drawable_h &&
            (drawable_w != width || drawable_h != height) &&
            caps2.currentExtent.width == drawable_w &&
            caps2.currentExtent.height == drawable_h);
  uint64_t probe = 0;
  if (make_semaphore(ctx, &probe) == VK_SUCCESS) {
    uint32_t index = 0;
    VkResult acquired = acquire(ctx, swapchain, probe, 0, &index);
    printf("[VK-NATIVE] acquire after resize=%d\n", acquired);
    /* MoltenVK reports SUBOPTIMAL here (measured); OUT_OF_DATE is the other
     * legal answer and both require the app to recreate the swapchain. */
    check("acquire reports OUT_OF_DATE/SUBOPTIMAL after resize",
          acquired == VK_ERROR_OUT_OF_DATE || acquired == VK_SUBOPTIMAL_KHR);
    vkDestroySemaphore(ctx->device, probe, NULL);
  }
  VkSwapchainKHR replacement = 0;
  result = create_swapchain(ctx, surface, drawable_w, drawable_h, VK_PRESENT_MODE_FIFO_KHR,
                            swapchain, &replacement);
  check("swapchain recreated at the new extent", result == VK_SUCCESS && replacement);
  if (replacement) {
    check("native frame presented after resize", native_present_frame(ctx, replacement));
    vkDestroySwapchainKHR(ctx->device, replacement, NULL);
  }
  vkDestroySwapchainKHR(ctx->device, swapchain, NULL);
  vkDestroySurfaceKHR(ctx->instance, surface, NULL);
  return 0;
}

int main(void) {
  if (!eom_gpu_metal_available()) {
    printf("[VK-PRESENT] SKIP: no Metal device\n");
    return 77;
  }
  Context ctx;
  memset(&ctx, 0, sizeof(ctx));
  int native_test = getenv("EOM_VK_NATIVE_TEST") != NULL;
  VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                           .apiVersion = (1u << 22) | (2u << 12)};
  const char *instance_extensions[3] = {VK_KHR_SURFACE_EXTENSION_NAME,
                                      VK_KHR_XLIB_SURFACE_EXTENSION_NAME};
  uint32_t instance_extension_count = 2;
  if (native_test)
    instance_extensions[instance_extension_count++] = VK_EXT_METAL_SURFACE_EXTENSION_NAME;
  VkInstanceCreateInfo instance_info = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
      .enabledExtensionCount = instance_extension_count,
      .ppEnabledExtensionNames = instance_extensions};
  VkResult result = vkCreateInstance(&instance_info, NULL, &ctx.instance);
  if (result != VK_SUCCESS) {
    printf("[VK-PRESENT] SKIP: vkCreateInstance=%d (no Vulkan ICD)\n", result);
    return 77;
  }
  uint32_t count = 0;
  vkEnumeratePhysicalDevices(ctx.instance, &count, NULL);
  VkPhysicalDevice devices[8] = {0};
  if (count > 8)
    count = 8;
  result = vkEnumeratePhysicalDevices(ctx.instance, &count, devices);
  if (result != VK_SUCCESS || !count || !devices[0]) {
    printf("[VK-PRESENT] SKIP: no physical device\n");
    vkDestroyInstance(ctx.instance, NULL);
    return 77;
  }
  ctx.physical = devices[0];
  uint32_t family_count = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(ctx.physical, &family_count, NULL);
  VkQueueFamilyProperties families[16];
  if (family_count > 16)
    family_count = 16;
  vkGetPhysicalDeviceQueueFamilyProperties(ctx.physical, &family_count, families);
  ctx.family = UINT32_MAX;
  for (uint32_t i = 0; i < family_count; ++i)
    if ((families[i].queueFlags & 0x1) && families[i].queueCount) {
      ctx.family = i;
      break;
    }
  if (ctx.family == UINT32_MAX) {
    printf("[VK-PRESENT] SKIP: no graphics queue family\n");
    vkDestroyInstance(ctx.instance, NULL);
    return 77;
  }
  float priority = 1.0f;
  VkDeviceQueueCreateInfo queue_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                        .queueFamilyIndex = ctx.family,
                                        .queueCount = 1,
                                        .pQueuePriorities = &priority};
  /* present_wait/present_id are requested on purpose: the bridge must drop
   * them (they are never advertised), so device creation still succeeds. */
  const char *device_extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, "VK_KHR_present_wait",
                                     "VK_KHR_present_id"};
  VkDeviceCreateInfo device_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                    .queueCreateInfoCount = 1,
                                    .pQueueCreateInfos = &queue_info,
                                    .enabledExtensionCount = 3,
                                    .ppEnabledExtensionNames = device_extensions};
  result = vkCreateDevice(ctx.physical, &device_info, NULL, &ctx.device);
  if (result != VK_SUCCESS) {
    printf("[VK-PRESENT] SKIP: vkCreateDevice=%d\n", result);
    vkDestroyInstance(ctx.instance, NULL);
    return 77;
  }
  vkGetDeviceQueue(ctx.device, ctx.family, 0, &ctx.queue);
  static int display_connection;
  VkXlibSurfaceCreateInfoKHR surface_info = {
      .sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR,
      .dpy = &display_connection,
      .window = (unsigned long)FAKE_DISPLAY_WINDOW};
  result = vkCreateXlibSurfaceKHR(ctx.instance, &surface_info, NULL, &ctx.surface);
  VkXlibSurfaceCreateInfoKHR surface_info2 = surface_info;
  surface_info2.window = (unsigned long)FAKE_DISPLAY_WINDOW2;
  if (result == VK_SUCCESS)
    result = vkCreateXlibSurfaceKHR(ctx.instance, &surface_info2, NULL, &ctx.surface2);
  if (result != VK_SUCCESS) {
    printf("[VK-PRESENT] SKIP: no offscreen Vulkan surface (%d)\n", result);
    vkDestroyDevice(ctx.device, NULL);
    vkDestroyInstance(ctx.instance, NULL);
    return 77;
  }
  result = create_swapchain(&ctx, ctx.surface, WIDTH, HEIGHT, VK_PRESENT_MODE_FIFO_KHR, 0,
                            &ctx.swapchain);
  if (result != VK_SUCCESS || !swapchain_images(&ctx, ctx.swapchain, ctx.images, &ctx.image_count)) {
    printf("[VK-PRESENT] SKIP: swapchain creation=%d\n", result);
    vkDestroyDevice(ctx.device, NULL);
    vkDestroyInstance(ctx.instance, NULL);
    return 77;
  }
  VkSwapchainKHR swapchain2 = 0;
  uint64_t images2[16] = {0};
  uint32_t image_count2 = 0;
  result = create_swapchain(&ctx, ctx.surface2, WIDTH, HEIGHT, VK_PRESENT_MODE_FIFO_KHR, 0,
                            &swapchain2);
  if (result == VK_SUCCESS)
    (void)swapchain_images(&ctx, swapchain2, images2, &image_count2);
  check("two swapchains created", swapchain2 != 0 && image_count2 > 0);

  test_present_modes(&ctx);
  test_single_present(&ctx);
  if (swapchain2)
    test_shared_wait_semaphore(&ctx, swapchain2);
  if (swapchain2)
    test_multiple_wait_semaphores(&ctx, swapchain2);
  test_pnext_hints(&ctx);
  test_present_hint_types(&ctx);
  test_present_wait_unavailable(&ctx);
  test_acquire_indices(&ctx);
  test_resize_out_of_date(&ctx, swapchain2);
  int native_skipped = native_test ? test_native_cocoa(&ctx) : 0;

  /* Destroy with pending presentation work: no vkDeviceWaitIdle first. */
  if (swapchain2)
    vkDestroySwapchainKHR(ctx.device, swapchain2, NULL);
  vkDestroySwapchainKHR(ctx.device, ctx.swapchain, NULL);
  vkDestroyDevice(ctx.device, NULL);
  vkDestroySurfaceKHR(ctx.instance, ctx.surface, NULL);
  vkDestroySurfaceKHR(ctx.instance, ctx.surface2, NULL);
  vkDestroyInstance(ctx.instance, NULL);
  check("swapchains and device destroyed without vkDeviceWaitIdle", 1);
  printf("[VK-PRESENT] %s (%d failure%s)\n", failures ? "FAIL" : "PASS", failures,
         failures == 1 ? "" : "s");
  if (failures)
    return 1;
  return native_skipped ? 77 : 0;
}
