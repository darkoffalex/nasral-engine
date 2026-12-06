#pragma once

#include <nasral/ecs/entity_view.h>
#include <nasral/res/components.h>
#include <nasral/gfx/components.h>

#define GFX_RAYTRACING_PASS_COMPONENTS \
    ecs::UidComponent, \
    ecs::NameComponent, \
    gfx::RayTracingPassComponent, \
    gfx::ShaderHandlesComponent, \
    res::ResourcesComponent

#define GFX_RAYTRACING_PASS_DIRTY_TAGS \
    gfx::DirtyHandlesComponent, \
    ecs::DirtyStateComponent

#define GFX_RAYTRACING_PASS_OPT_TAGS \
    gfx::RenderComponent, \
    ecs::NextComponent, \
    ecs::PrevComponent

namespace nasral::gfx
{
    class RayTracingPassView : public ecs::EntityView<GFX_RAYTRACING_PASS_COMPONENTS>
    {
    public:
        using EntityView::EntityView;

        enum ResIndices : size_t
        {
            eRayTracingPassShader = 0,
        };

        static RayTracingPassView setup(ecs::Manager* ecs
            , const ecs::EntityId& id
            , const RayTracingPassDesc& desc);

        [[nodiscard]] const UniqueId& uid();
        [[nodiscard]] const std::string& name();
        [[nodiscard]] const handles::ShaderProgram& shader_program() const;
        [[nodiscard]] ecs::EntityId next_pass() const;
        [[nodiscard]] ecs::EntityId prev_pass() const;
        [[nodiscard]] bool is_ready() const;
        [[nodiscard]] bool is_active() const;
        [[nodiscard]] bool is_resources_requested() const;

        void set_name(const std::string& name);
        void set_shader_resource(const res::ResourceId& resource_id) const;
        void destroy(bool immediate = false) const;
        void request_resources(bool immediate = false) const;
        void activate(bool immediate = false) const;
        void deactivate(bool immediate = false) const;
        void switch_activity(bool immediate = false) const;

    private:
        void invalidate_handles() const;
        void set_resource(const res::ResourceId& resource_id, size_t index) const;
    };
}
