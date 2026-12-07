/*
 * First Vulkan work on the phone, with img-pvr's driver loaded directly (no
 * loader): a buffer fill, a render pass clear and one triangle, each read back
 * by the CPU. Needs dgpu=6. Build: build-vktest.sh.
 *
 *   ./vktest [path to libvulkan_powervr_mesa.dylib] [clear|triangle|fill size in bytes]
 *
 * Without a second argument everything runs. Buffer GPU addresses are printed so
 * that a fault address in the kernel log can be placed.
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#include "vktest_spv.h"

#define DIM	64u
#define BYTES	(DIM * DIM * 4u)
#define FILL	0xc0def00du
#define CLEAR	0xff996633u	/* RGBA bytes 33 66 99 ff */
#define RED	0xff0000ffu

#define CHECK(call) do { \
	VkResult r_ = (call); \
	if (r_ != VK_SUCCESS) { \
		printf("FAILED line %d: %s -> %d\n", __LINE__, #call, r_); \
		exit(1); \
	} \
} while (0)

#define INSTANCE_FUNCS(X) \
	X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
	X(vkGetPhysicalDeviceMemoryProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr)

#define DEVICE_FUNCS(X) \
	X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) \
	X(vkAllocateMemory) X(vkBindBufferMemory) X(vkMapMemory) \
	X(vkInvalidateMappedMemoryRanges) X(vkFlushMappedMemoryRanges) \
	X(vkCreateImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) \
	X(vkCreateImageView) X(vkCreateRenderPass) X(vkCreateFramebuffer) \
	X(vkCreateShaderModule) X(vkCreatePipelineLayout) X(vkCreateGraphicsPipelines) \
	X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) \
	X(vkEndCommandBuffer) X(vkCmdFillBuffer) X(vkCmdPipelineBarrier) \
	X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) \
	X(vkCmdBindVertexBuffers) X(vkCmdDraw) X(vkCmdCopyImageToBuffer) \
	X(vkCreateFence) X(vkResetFences) X(vkQueueSubmit) X(vkWaitForFences) \
	X(vkGetBufferDeviceAddress)

#define DECLARE(f) static PFN_##f f;
INSTANCE_FUNCS(DECLARE)
DEVICE_FUNCS(DECLARE)

/* the driver is built without its debug logging; errors arrive here */
static VKAPI_ATTR VkBool32 VKAPI_CALL report(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT types, const VkDebugUtilsMessengerCallbackDataEXT *data,
    void *user)
{
	printf("driver: %s\n", data->pMessage);
	return VK_FALSE;
}

static VkDevice dev;
static VkQueue queue;
static VkCommandBuffer cmd;
static VkFence fence;
static VkPhysicalDeviceMemoryProperties memory;

struct buffer {
	VkBuffer buf;
	VkDeviceMemory mem;
	uint32_t *map;
};

static VkDeviceMemory allocate(const VkMemoryRequirements *req, VkMemoryPropertyFlags want)
{
	VkMemoryAllocateInfo info = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = req->size,
	};
	VkMemoryAllocateFlagsInfo flags = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
		.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT,
	};
	VkDeviceMemory mem;

	info.pNext = &flags;

	for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
		if ((req->memoryTypeBits & (1u << i)) &&
		    (memory.memoryTypes[i].propertyFlags & want) == want) {
			info.memoryTypeIndex = i;
			CHECK(vkAllocateMemory(dev, &info, NULL, &mem));
			return mem;
		}
	}
	printf("FAILED: no memory type with flags 0x%x in 0x%x\n", want, req->memoryTypeBits);
	exit(1);
}

static struct buffer buffer_create(VkDeviceSize size, VkBufferUsageFlags usage)
{
	VkBufferCreateInfo info = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.size = size, .usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
	};
	VkMemoryRequirements req;
	struct buffer b;

	CHECK(vkCreateBuffer(dev, &info, NULL, &b.buf));
	vkGetBufferMemoryRequirements(dev, b.buf, &req);
	b.mem = allocate(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
	CHECK(vkBindBufferMemory(dev, b.buf, b.mem, 0));
	CHECK(vkMapMemory(dev, b.mem, 0, VK_WHOLE_SIZE, 0, (void **)&b.map));
	VkBufferDeviceAddressInfo address = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = b.buf,
	};
	printf("  buffer of %u bytes at GPU 0x%llx\n", (unsigned)size,
	    (unsigned long long)vkGetBufferDeviceAddress(dev, &address));
	return b;
}

static void flush(const struct buffer *b)
{
	VkMappedMemoryRange range = {
		.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
		.memory = b->mem, .size = VK_WHOLE_SIZE,
	};

	CHECK(vkFlushMappedMemoryRanges(dev, 1, &range));
}

static void invalidate(const struct buffer *b)
{
	VkMappedMemoryRange range = {
		.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
		.memory = b->mem, .size = VK_WHOLE_SIZE,
	};

	CHECK(vkInvalidateMappedMemoryRanges(dev, 1, &range));
}

static void begin(void)
{
	VkCommandBufferBeginInfo info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
	};

	CHECK(vkBeginCommandBuffer(cmd, &info));
}

/* make the transfer writes visible to the CPU, submit and wait */
static void submit(const char *what)
{
	VkMemoryBarrier barrier = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_HOST_READ_BIT,
	};
	VkSubmitInfo info = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
		.commandBufferCount = 1, .pCommandBuffers = &cmd,
	};

	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
	    0, 1, &barrier, 0, NULL, 0, NULL);
	CHECK(vkEndCommandBuffer(cmd));
	CHECK(vkResetFences(dev, 1, &fence));
	printf("%s: submitting\n", what);
	CHECK(vkQueueSubmit(queue, 1, &info, fence));
	CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull));
	printf("%s: fence signalled\n", what);
}

static int expect(const char *what, uint32_t got, uint32_t want)
{
	printf("%s: 0x%08x, expected 0x%08x%s\n", what, got, want, got == want ? "" : "  WRONG");
	return got != want;
}

/* where the buffer holds the fill value, as runs of word indices */
static void runs(const char *when, const uint32_t *map, uint32_t words)
{
	uint32_t good = 0, shown = 0, other = 0;

	printf("  %s:", when);
	for (uint32_t i = 0, start = 0; i <= words; i++) {
		int hit = i < words && map[i] == FILL;

		if (i < words) {
			good += hit;
			if (!hit && map[i] != 0)
				other = map[i];
		}
		if (i && (i == words || hit != (map[i - 1] == FILL))) {
			if (map[i - 1] == FILL && shown++ < 6)
				printf(" [%u..%u]", start, i - 1);
			start = i;
		}
	}
	printf(" %u/%u filled", good, words);
	if (other)
		printf(", another value 0x%08x", other);
	printf("\n");
}

/* one fill of "bytes"; returns the number of words that did not arrive */
static uint32_t fill_once(VkDeviceSize bytes, struct buffer *keep)
{
	struct buffer b = buffer_create(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
	uint32_t words = bytes / 4, bad = 0;
	char what[32];

	snprintf(what, sizeof(what), "fill %u", (unsigned)bytes);
	memset(b.map, 0, bytes);
	flush(&b);
	begin();
	vkCmdFillBuffer(cmd, b.buf, 0, VK_WHOLE_SIZE, FILL);
	submit(what);
	invalidate(&b);
	runs(what, b.map, words);
	if (keep)
		*keep = b;
	for (uint32_t i = 0; i < words; i++)
		bad += b.map[i] != FILL;
	return bad;
}

static int test_fill(void)
{
	static const uint32_t sizes[] = { 64, 128, 256, 4096, BYTES, 65536 };
	uint32_t failed = 0;

	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
		failed += fill_once(sizes[i], NULL) != 0;

	/* do writes sit in the GPU's cache until something larger evicts them? */
	struct buffer small;

	fill_once(4096, &small);
	fill_once(4u << 20, NULL);
	runs("the 4096 buffer after a 4 MiB fill", small.map, 1024);
	printf("fill: %s\n", failed ? "FAILED" : "PASS");
	return failed != 0;
}

static VkShaderModule shader(const uint32_t *code, size_t size)
{
	VkShaderModuleCreateInfo info = {
		.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		.codeSize = size, .pCode = code,
	};
	VkShaderModule m;

	CHECK(vkCreateShaderModule(dev, &info, NULL, &m));
	return m;
}

static VkPipeline pipeline_create(VkRenderPass pass)
{
	VkPipelineLayoutCreateInfo layout_info = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
	};
	VkPipelineShaderStageCreateInfo stages[2] = {
		{ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		  .stage = VK_SHADER_STAGE_VERTEX_BIT,
		  .module = shader(vert_spv, sizeof(vert_spv)), .pName = "main" },
		{ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		  .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
		  .module = shader(frag_spv, sizeof(frag_spv)), .pName = "main" },
	};
	VkVertexInputBindingDescription binding = { .stride = 8 };
	VkVertexInputAttributeDescription attribute = { .format = VK_FORMAT_R32G32_SFLOAT };
	VkPipelineVertexInputStateCreateInfo input = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
		.vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &binding,
		.vertexAttributeDescriptionCount = 1, .pVertexAttributeDescriptions = &attribute,
	};
	VkPipelineInputAssemblyStateCreateInfo assembly = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
		.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
	};
	VkViewport viewport = { .width = DIM, .height = DIM, .maxDepth = 1 };
	VkRect2D scissor = { .extent = { DIM, DIM } };
	VkPipelineViewportStateCreateInfo view = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
		.viewportCount = 1, .pViewports = &viewport,
		.scissorCount = 1, .pScissors = &scissor,
	};
	VkPipelineRasterizationStateCreateInfo raster = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
		.polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
		.lineWidth = 1,
	};
	VkPipelineMultisampleStateCreateInfo multisample = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
		.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
	};
	VkPipelineColorBlendAttachmentState attachment = { .colorWriteMask = 0xf };
	VkPipelineColorBlendStateCreateInfo blend = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
		.attachmentCount = 1, .pAttachments = &attachment,
	};
	VkGraphicsPipelineCreateInfo info = {
		.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
		.stageCount = 2, .pStages = stages,
		.pVertexInputState = &input, .pInputAssemblyState = &assembly,
		.pViewportState = &view, .pRasterizationState = &raster,
		.pMultisampleState = &multisample, .pColorBlendState = &blend,
		.renderPass = pass,
	};
	VkPipeline pipeline;

	CHECK(vkCreatePipelineLayout(dev, &layout_info, NULL, &info.layout));
	CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &info, NULL, &pipeline));
	return pipeline;
}

/* clear a DIM x DIM target, optionally draw a red triangle, copy it out */
static int test_render(int first, int last)
{
	VkImageCreateInfo image_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
		.extent = { DIM, DIM, 1 }, .mipLevels = 1, .arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
		.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
	};
	VkImageViewCreateInfo view_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
		.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
	};
	VkAttachmentDescription attachment = {
		.format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
		.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
		.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
		.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
		.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
	};
	VkAttachmentReference color = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	VkSubpassDescription subpass = {
		.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
		.colorAttachmentCount = 1, .pColorAttachments = &color,
	};
	VkSubpassDependency out = {
		.srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
		.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
		.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
		.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
	};
	VkRenderPassCreateInfo pass_info = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
		.attachmentCount = 1, .pAttachments = &attachment,
		.subpassCount = 1, .pSubpasses = &subpass,
		.dependencyCount = 1, .pDependencies = &out,
	};
	VkImage image;
	VkImageView view;
	VkRenderPass pass;
	VkFramebuffer fb;
	VkMemoryRequirements req;

	CHECK(vkCreateImage(dev, &image_info, NULL, &image));
	vkGetImageMemoryRequirements(dev, image, &req);
	CHECK(vkBindImageMemory(dev, image, allocate(&req, 0), 0));
	view_info.image = image;
	CHECK(vkCreateImageView(dev, &view_info, NULL, &view));
	CHECK(vkCreateRenderPass(dev, &pass_info, NULL, &pass));

	VkFramebufferCreateInfo fb_info = {
		.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
		.renderPass = pass, .attachmentCount = 1, .pAttachments = &view,
		.width = DIM, .height = DIM, .layers = 1,
	};
	CHECK(vkCreateFramebuffer(dev, &fb_info, NULL, &fb));

	struct buffer b = buffer_create(BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
	struct buffer vertices = buffer_create(24, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
	const float triangle[6] = { -0.5f, -0.5f, 0.5f, -0.5f, 0.0f, 0.5f };
	VkClearValue clear = { .color = { .float32 = { 0.2f, 0.4f, 0.6f, 1.0f } } };
	VkRenderPassBeginInfo rp = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderPass = pass, .framebuffer = fb,
		.renderArea = { .extent = { DIM, DIM } },
		.clearValueCount = 1, .pClearValues = &clear,
	};
	VkBufferImageCopy copy = {
		.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.imageExtent = { DIM, DIM, 1 },
	};
	VkPipeline pipeline = VK_NULL_HANDLE;
	int failed = 0;

	memcpy(vertices.map, triangle, sizeof(triangle));
	flush(&vertices);

	for (int draw = first; draw <= last; draw++) {
		const char *name = draw ? "triangle" : "clear";
		int wrong;

		if (draw) {
			printf("triangle: compiling the pipeline\n");
			pipeline = pipeline_create(pass);
		}
		memset(b.map, 0, BYTES);
		flush(&b);
		begin();
		vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
		if (draw) {
			VkDeviceSize offset = 0;

			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
			vkCmdBindVertexBuffers(cmd, 0, 1, &vertices.buf, &offset);
			vkCmdDraw(cmd, 3, 1, 0, 0);
		}
		vkCmdEndRenderPass(cmd);
		vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		    b.buf, 1, &copy);
		submit(name);
		invalidate(&b);

		wrong = expect("  corner", b.map[0], CLEAR);
		wrong += expect("  centre", b.map[DIM * (DIM / 2) + DIM / 2], draw ? RED : CLEAR);
		if (draw) {
			uint32_t red = 0, other = 0;

			for (uint32_t i = 0; i < DIM * DIM; i++) {
				red += b.map[i] == RED;
				other += b.map[i] != RED && b.map[i] != CLEAR;
			}
			/* the triangle covers an eighth of the target: 512 pixels */
			printf("  %u red pixels (about 512), %u of another colour\n", red, other);
			wrong += red < 450 || red > 575 || other != 0;
		} else {
			uint32_t bad = 0;

			for (uint32_t i = 0; i < DIM * DIM; i++)
				bad += b.map[i] != CLEAR;
			printf("  %u pixels wrong\n", bad);
			wrong += bad != 0;
		}
		failed += wrong != 0;
		printf("%s: %s\n", name, wrong ? "FAILED" : "PASS");
	}
	return failed;
}

int main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : "./libvulkan_powervr_mesa.dylib";

	setvbuf(stdout, NULL, _IONBF, 0);	/* keep the last line before a crash */

	void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	if (!lib) {
		printf("dlopen: %s\n", dlerror());
		return 1;
	}
	PFN_vkGetInstanceProcAddr gipa =
	    (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
	if (!gipa) {
		printf("no vk_icdGetInstanceProcAddr\n");
		return 1;
	}

	PFN_vkCreateInstance create_instance =
	    (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
	VkApplicationInfo app = {
		.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
		.apiVersion = VK_API_VERSION_1_2,
	};
	const char *debug_utils = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
	VkDebugUtilsMessengerCreateInfoEXT messenger_info = {
		.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
		.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
		    VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
		.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
		    VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
		.pfnUserCallback = report,
	};
	VkInstanceCreateInfo instance_info = {
		.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
		.pApplicationInfo = &app,
		.enabledExtensionCount = 1, .ppEnabledExtensionNames = &debug_utils,
	};
	VkInstance instance;

	CHECK(create_instance(&instance_info, NULL, &instance));
	printf("instance ok\n");
#define LOAD_INSTANCE(f) \
	if (!(f = (PFN_##f)gipa(instance, #f))) { printf("no %s\n", #f); return 1; }
	INSTANCE_FUNCS(LOAD_INSTANCE)

	PFN_vkCreateDebugUtilsMessengerEXT create_messenger =
	    (PFN_vkCreateDebugUtilsMessengerEXT)gipa(instance, "vkCreateDebugUtilsMessengerEXT");
	VkDebugUtilsMessengerEXT messenger;
	CHECK(create_messenger(instance, &messenger_info, NULL, &messenger));

	uint32_t count = 1;
	VkPhysicalDevice gpu;
	VkResult r = vkEnumeratePhysicalDevices(instance, &count, &gpu);

	if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || count == 0) {
		printf("FAILED: no physical device (result %d, count %u)\n", r, count);
		return 1;
	}
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(gpu, &props);
	vkGetPhysicalDeviceMemoryProperties(gpu, &memory);
	printf("device \"%s\", Vulkan %u.%u.%u\n", props.deviceName,
	    VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion),
	    VK_API_VERSION_PATCH(props.apiVersion));

	float priority = 1;
	VkDeviceQueueCreateInfo queue_info = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
		.queueCount = 1, .pQueuePriorities = &priority,	/* family 0: graphics */
	};
	VkPhysicalDeviceVulkan12Features features = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
		.bufferDeviceAddress = VK_TRUE,
	};
	VkDeviceCreateInfo device_info = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
		.pNext = &features,
		.queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info,
	};

	CHECK(vkCreateDevice(gpu, &device_info, NULL, &dev));
	printf("device ok\n");
#define LOAD_DEVICE(f) \
	if (!(f = (PFN_##f)vkGetDeviceProcAddr(dev, #f))) { printf("no %s\n", #f); return 1; }
	DEVICE_FUNCS(LOAD_DEVICE)
	vkGetDeviceQueue(dev, 0, 0, &queue);

	VkCommandPoolCreateInfo pool_info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
		.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
	};
	VkCommandBufferAllocateInfo cmd_info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
		.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
	};
	VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };

	CHECK(vkCreateCommandPool(dev, &pool_info, NULL, &cmd_info.commandPool));
	CHECK(vkAllocateCommandBuffers(dev, &cmd_info, &cmd));
	CHECK(vkCreateFence(dev, &fence_info, NULL, &fence));

	const char *only = argc > 2 ? argv[2] : NULL;
	int failed = 0;

	if (!only) {
		failed = test_fill();
		failed += test_render(0, 1);
	} else if (strcmp(only, "clear") == 0) {
		failed = test_render(0, 0);
	} else if (strcmp(only, "triangle") == 0) {
		failed = test_render(1, 1);
	} else {
		failed = fill_once(strtoul(only, NULL, 0), NULL) != 0;
	}
	printf(failed ? "SOME TESTS FAILED\n" : "ALL PASS\n");
	/* no teardown: process exit releases the driver's resources */
	return failed != 0;
}
