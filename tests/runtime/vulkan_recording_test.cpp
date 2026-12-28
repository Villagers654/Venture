#include <doctest/doctest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

#include "core/hle_runtime.h"
#include "core/thread_runtime.h"
#include "gfx/pipeline_trace.h"
#include "platform/profile.h"
#include "vulkan_test_support.h"

namespace {
namespace recording_vertex {
#include "foveation_vulkan.vert.inc"
}

// A record holds x0..x7, two stack arguments and a guest function pointer.
// Keep argument loading, native driver calls and JIT exits in the measurement.
// Do not include command buffer reset, pipeline creation or GPU execution.
using Call = std::array<std::uint64_t, 11>;
void replay(const char* name, venture::test::VulkanDevice& gpu, const VkRenderPassBeginInfo* pass,
            VkPipeline pipeline, const std::vector<Call>& calls, int iterations) {
  using namespace venture;
  using test::vk_call;
  auto& thread = GuestThread::adopt_current();
  auto& cpu = thread.cpu();
  const auto host = platform::profile_current_thread();
  REQUIRE(calls.size() * sizeof(Call) <= 4096);
  std::vector<std::uint32_t> code{0xd10043ffu};  // sub sp, sp, #16
  for (std::uint32_t i = 0; i < calls.size(); ++i) {
    const auto offset = static_cast<std::uint32_t>(i * sizeof(Call));
    code.push_back(0x91000295u | (offset << 10));  // add x21, x20, #offset
    code.insert(code.end(), {
        0xa94006a0u, 0xa9410ea2u, 0xa94216a4u, 0xa9431ea6u,  // ldp x0..x7
        0xa94426a8u, 0xa90027e8u,  // ldp x8, x9, [x21, #64] / stp x8, x9, [sp]
        0xf9402ab6u, 0xd63f02c0u,  // ldr x22, [x21, #80] / blr x22
    });
  }
  code.push_back(0xf1000673u);  // subs x19, x19, #1
  const auto loop = 1u - static_cast<std::uint32_t>(code.size());
  code.push_back(0x54000001u | ((loop & 0x7ffff) << 5));  // b.ne to first call
  code.push_back(0x910043ffu);  // add sp, sp, #16
  code.push_back(0xd4000001u | (kSvcReturnToHost << 5));
  const auto entry = hle::code_stub(code, name);

  for (int sample = -1; sample < 8; ++sample) {
    const int count = sample < 0 ? 64 : iterations;
    REQUIRE(vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
    gpu.begin();
    if (pass) {
      VkViewport view{0, 0, 16, 16, 0, 1};
      vk_call("vkCmdBeginRenderPass", gpu.command, pass, VK_SUBPASS_CONTENTS_INLINE);
      vk_call("vkCmdBindPipeline", gpu.command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
      vk_call("vkCmdSetViewport", gpu.command, 0u, 1u, &view);
      vk_call("vkCmdSetScissor", gpu.command, 0u, 1u, &pass->renderArea);
    }
    const auto sp = cpu.sp();
    cpu.set_x(19, count);
    cpu.set_x(20, h2g(calls.data()));
    cpu.set_pc(entry);
    const auto before = vulkan::forwarding_sample();
    std::uint64_t cpu_begin{}, cpu_end{};
    const bool timed = platform::profile_cpu_time(host, cpu_begin);
    const auto start = std::chrono::steady_clock::now();
    thread.run_until_return(0);
    const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
    const auto cpu_ns = timed && platform::profile_cpu_time(host, cpu_end) && cpu_end >= cpu_begin ?
        static_cast<double>(cpu_end - cpu_begin) / count : -1.0;
    const auto after = vulkan::forwarding_sample();
    REQUIRE(cpu.x(19) == 0);
    REQUIRE(cpu.sp() == sp);
    if (pass) vk_call("vkCmdEndRenderPass", gpu.command);
    REQUIRE(vk_call("vkEndCommandBuffer", gpu.command) == VK_SUCCESS);
    if (sample < 0) continue;  // warm up the guest code and dispatch tables
    unsigned long long accelerated = 0, total = 0;
    for (const auto& counter : after.calls) {
      accelerated += counter.in_jit;
      total += counter.calls;
    }
    if (total) REQUIRE(total == std::uint64_t(count) * calls.size());
    const auto bumps = static_cast<unsigned long long>(after.layer_generation - before.layer_generation);
    std::printf("REC %s %d %zu %d %.3f %llu %llu %llu %.3f\n", name, sample, calls.size(), count,
                elapsed.count() / count, bumps, accelerated, total, cpu_ns);
  }
}
}  // namespace

TEST_CASE("Vulkan recording replay" * doctest::skip()) {
  using namespace venture;
  using test::vk_call;
  test::VulkanDevice gpu(true);
  if (!(vulkan::command_queue_flags(gpu.command) & VK_QUEUE_GRAPHICS_BIT)) {
    MESSAGE("Recording replay requires a graphics queue");
    return;
  }
  VkSubpassDescription subpass{};
  subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
  rpi.subpassCount = 1;
  rpi.pSubpasses = &subpass;
  VkRenderPass pass{};
  REQUIRE(vk_call("vkCreateRenderPass", gpu.device, &rpi, nullptr, &pass) == VK_SUCCESS);
  VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
  fi.renderPass = pass;
  fi.width = fi.height = 16;
  fi.layers = 1;
  VkFramebuffer framebuffer{};
  REQUIRE(vk_call("vkCreateFramebuffer", gpu.device, &fi, nullptr, &framebuffer) == VK_SUCCESS);
  VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
  bi.renderPass = pass;
  bi.framebuffer = framebuffer;
  bi.renderArea = {{0, 0}, {16, 16}};
  VkShaderModuleCreateInfo shader_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  shader_info.codeSize = sizeof(recording_vertex::decode_shader);
  shader_info.pCode = recording_vertex::decode_shader;
  VkShaderModule shader{};
  REQUIRE(vk_call("vkCreateShaderModule", gpu.device, &shader_info, nullptr, &shader) == VK_SUCCESS);
  VkDescriptorSetLayoutCreateInfo set_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  VkDescriptorSetLayout set_layout{};
  REQUIRE(vk_call("vkCreateDescriptorSetLayout", gpu.device, &set_ci, nullptr, &set_layout) == VK_SUCCESS);
  VkDescriptorPoolCreateInfo pool_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1};
  pool_ci.maxSets = pool_ci.poolSizeCount = 1;
  pool_ci.pPoolSizes = &pool_size;
  VkDescriptorPool pool{};
  REQUIRE(vk_call("vkCreateDescriptorPool", gpu.device, &pool_ci, nullptr, &pool) == VK_SUCCESS);
  VkDescriptorSetAllocateInfo set_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  set_ai.descriptorPool = pool;
  set_ai.descriptorSetCount = 1;
  set_ai.pSetLayouts = &set_layout;
  VkDescriptorSet set{};
  REQUIRE(vk_call("vkAllocateDescriptorSets", gpu.device, &set_ai, &set) == VK_SUCCESS);
  VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT, 0, 4};
  layout_info.setLayoutCount = 1;
  layout_info.pSetLayouts = &set_layout;
  layout_info.pushConstantRangeCount = 1;
  layout_info.pPushConstantRanges = &range;
  VkPipelineLayout layout{};
  REQUIRE(vk_call("vkCreatePipelineLayout", gpu.device, &layout_info, nullptr, &layout) == VK_SUCCESS);
  VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
  stage.stage = VK_SHADER_STAGE_VERTEX_BIT;
  stage.module = shader;
  stage.pName = "main";
  VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  raster.lineWidth = 1;
  raster.rasterizerDiscardEnable = VK_TRUE;
  VkDynamicState states[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic.dynamicStateCount = 2;
  dynamic.pDynamicStates = states;
  VkPipelineViewportStateCreateInfo viewport_state{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  viewport_state.viewportCount = viewport_state.scissorCount = 1;
  VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  pi.stageCount = 1;
  pi.pStages = &stage;
  pi.pVertexInputState = &input;
  pi.pInputAssemblyState = &assembly;
  pi.pRasterizationState = &raster;
  pi.pViewportState = &viewport_state;
  pi.pDynamicState = &dynamic;
  pi.layout = layout;
  pi.renderPass = pass;
  pi.basePipelineIndex = -1;
  VkPipeline pipeline{};
  REQUIRE(vk_call("vkCreateGraphicsPipelines", gpu.device, nullptr, 1u, &pi, nullptr, &pipeline) == VK_SUCCESS);
  for (int i = 0; i < 1000 && gfx::pipeline_pending(pipeline); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  REQUIRE_FALSE(gfx::pipeline_pending(pipeline));

  VkViewport view{0, 0, 16, 16, 0, 1};
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  VkMemoryBarrier2 mb2{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
  mb2.srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
  mb2.dstStageMask = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT;
  VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  dep.memoryBarrierCount = 1;
  dep.pMemoryBarriers = &mb2;
  std::array<VkMemoryBarrier2, 16> batch{};
  batch.fill(mb2);
  auto grouped = dep;
  grouped.memoryBarrierCount = batch.size();
  grouped.pMemoryBarriers = batch.data();
  test::VulkanBuffer buffer(gpu, 64);
  VkBufferMemoryBarrier bb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
  bb.buffer = buffer.buffer;
  bb.size = VK_WHOLE_SIZE;
  bb.srcQueueFamilyIndex = bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  test::VulkanImage image(gpu, VK_FORMAT_R8G8B8A8_UNORM, 8, 8);
  VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  ib.image = image.image;
  ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  VkCommandBuffer other{};
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = gpu.pool;
  ai.commandBufferCount = 1;
  auto command = [&](const char* name, auto... args) {
    static_assert(sizeof...(args) <= 10);
    Call words{test::vk_word(args)...};
    words.back() = vulkan::device_proc(gpu.device, name);
    REQUIRE(words.back());
    return words;
  };
  const auto mask = command("vkCmdSetDeviceMask", gpu.command, 1u);
  const auto viewport = command("vkCmdSetViewport", gpu.command, 0u, 1u, &view);
  const auto scissor = command("vkCmdSetScissor", gpu.command, 0u, 1u, &bi.renderArea);
  const auto bind = command("vkCmdBindPipeline", gpu.command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
  const auto descriptors = command("vkCmdBindDescriptorSets", gpu.command, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                   layout, 0u, 1u, &set, 0u, nullptr);
  const auto push = command("vkCmdPushConstants", gpu.command, layout, VK_SHADER_STAGE_VERTEX_BIT, 0u, 4u, &range.size);
  const auto draw = command("vkCmdDraw", gpu.command, 3u, 1u, 0u, 0u);
  auto barrier = [&](const VkMemoryBarrier* memory, const VkBufferMemoryBarrier* buf, const VkImageMemoryBarrier* img) {
    return command("vkCmdPipelineBarrier", gpu.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                   VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0u, memory != nullptr, memory,
                   buf != nullptr, buf, img != nullptr, img);
  };
  const auto barrier2 = command("vkCmdPipelineBarrier2", gpu.command, &dep);
  const auto barrier2_batch = command("vkCmdPipelineBarrier2", gpu.command, &grouped);
  const auto alloc = command("vkAllocateCommandBuffers", gpu.device, &ai, &other);
  const auto free = command("vkFreeCommandBuffers", gpu.device, gpu.pool, 1u, &other);
  std::puts("REC case sample commands iterations wall_ns_per_group layer_changes in_jit calls cpu_ns_per_group");
  replay("scalar", gpu, nullptr, {}, {mask}, 20000);
  replay("viewport", gpu, nullptr, {}, {viewport}, 20000);
  replay("scissor", gpu, nullptr, {}, {scissor}, 20000);
  replay("pipeline", gpu, &bi, pipeline, {bind}, 20000);
  replay("descriptors", gpu, &bi, pipeline, {descriptors}, 20000);
  replay("push", gpu, &bi, pipeline, {push}, 20000);
  replay("draw", gpu, &bi, pipeline, {draw}, 20000);
  replay("barrier", gpu, nullptr, {}, {barrier(&mb, nullptr, nullptr)}, 12000);
  replay("barrier2", gpu, nullptr, {}, {barrier2}, 12000);
  replay("barrier2_batch", gpu, nullptr, {}, {barrier2_batch}, 8000);
  replay("buffer", gpu, nullptr, {}, {barrier(nullptr, &bb, nullptr)}, 12000);
  replay("image", gpu, nullptr, {}, {barrier(nullptr, nullptr, &ib)}, 12000);
  replay("draw_group", gpu, &bi, pipeline, {bind, descriptors, push, draw}, 8000);
  replay("churn", gpu, &bi, pipeline, {alloc, free, viewport, scissor, bind, descriptors, push, draw}, 600);
  std::vector<Call> mixed{alloc, free, viewport, scissor};
  for (unsigned i = 0; i < 8; ++i) mixed.insert(mixed.end(), {bind, descriptors, push, draw});
  replay("churn8", gpu, &bi, pipeline, mixed, 400);

  REQUIRE(vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  vk_call("vkDestroyPipeline", gpu.device, pipeline, nullptr);
  vk_call("vkDestroyPipelineLayout", gpu.device, layout, nullptr);
  vk_call("vkDestroyDescriptorPool", gpu.device, pool, nullptr);
  vk_call("vkDestroyDescriptorSetLayout", gpu.device, set_layout, nullptr);
  vk_call("vkDestroyShaderModule", gpu.device, shader, nullptr);
  vk_call("vkDestroyFramebuffer", gpu.device, framebuffer, nullptr);
  vk_call("vkDestroyRenderPass", gpu.device, pass, nullptr);
}
