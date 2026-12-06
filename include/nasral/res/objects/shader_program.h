#pragma once

#include <vulkan/vulkan.hpp>
#include <nasral/res/objects/resource.h>
#include <nasral/gfx/types.h>
#include <vulkan/utils/buffer.hpp>

namespace nasral::res
{
    class ShaderProgram final : public Resource
    {
    public:
        typedef std::unique_ptr<ShaderProgram> Ptr;

        struct Data
        {
            struct EntryPointInfo
            {
                vk::ShaderStageFlagBits stage;
                std::string name;
            };

            std::vector<uint32_t> code = {};
            gfx::ShaderProgramType program_type = gfx::ShaderProgramType::eRasterization;
            std::vector<EntryPointInfo> entry_points = {};
        };

        ShaderProgram(Manager* manager, const ResourceId& id, Loader<Data>::Ptr loader);
        ~ShaderProgram() override;

        ShaderProgram(const ShaderProgram&) = delete;
        ShaderProgram& operator=(const ShaderProgram&) = delete;

        void load() noexcept override;

        [[nodiscard]] const auto& vk_pipeline() const noexcept { return *vk_pipeline_; }
        [[nodiscard]] const auto& program_type() const noexcept { return program_type_; }
        [[nodiscard]] const auto& sbt_buffer() const noexcept { return sbt_buffer_; }
        [[nodiscard]] const auto& sbt_raygen_region() const noexcept { return sbt_raygen_region_; }
        [[nodiscard]] const auto& sbt_miss_region() const noexcept { return sbt_miss_region_; }
        [[nodiscard]] const auto& sbt_hit_region() const noexcept { return sbt_hit_region_; }
        [[nodiscard]] const auto& sbt_callable_region() const noexcept { return sbt_callable_region_; }

        [[nodiscard]] gfx::handles::ShaderProgram render_handles() const;

    private:
        struct RenderingAttachmentFormatInfo
        {
            std::vector<vk::Format> color_formats = {};
            vk::Format depth_format = vk::Format::eUndefined;
            vk::Format stencil_format = vk::Format::eUndefined;
        };

        void init_rasterization_pipeline(
            const vk::ShaderModule& module,
            const std::vector<Data::EntryPointInfo>& entry_points);

        void init_raytracing_pipeline(
            const vk::ShaderModule& module,
            const std::vector<Data::EntryPointInfo>& entry_points);

        void init_compute_pipeline(
            const vk::ShaderModule& module,
            const std::vector<Data::EntryPointInfo>& entry_points);

        [[nodiscard]] RenderingAttachmentFormatInfo attachment_formats() const;

    protected:
        Loader<Data>::Ptr loader_;
        gfx::ShaderProgramType program_type_;
        vk::UniquePipeline vk_pipeline_;
        std::unique_ptr<vk::utils::Buffer> sbt_buffer_;
        vk::StridedDeviceAddressRegionKHR sbt_raygen_region_{};
        vk::StridedDeviceAddressRegionKHR sbt_miss_region_{};
        vk::StridedDeviceAddressRegionKHR sbt_hit_region_{};
        vk::StridedDeviceAddressRegionKHR sbt_callable_region_{};
    };
}
