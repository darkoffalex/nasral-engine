#include "pch.h"

#include <nasral/gfx/entities/raytracing_pass.h>
#include <nasral/ecs/utils.h>
#include <nasral/res/manager.h>
#include <nasral/engine.h>

namespace nasral::gfx
{
    RayTracingPassView RayTracingPassView::setup(ecs::Manager *ecs,
        const ecs::EntityId &id,
        const RayTracingPassDesc &desc)
    {
        auto* res = ecs->engine()->res();

        // Активные ресурсы
        res::ResourcesComponent::IdsList resources_ids{};
        res::ResourcesComponent::ActiveList resources_active{};

        // Ресурс шейдерной программы
        if (const auto shader_res_id = res->find(desc.shader_program_path); shader_res_id.has_value()){
            resources_ids[eRayTracingPassShader] = shader_res_id.value();
            resources_active[eRayTracingPassShader] = true;
        }else{
            throw std::runtime_error("Shader program resource not found (" + desc.shader_program_path + ")");
        }

        // Добавить основные компоненты (RenderComponent - активны по умолчанию)
        ecs->add_components_immediate<GFX_RAYTRACING_PASS_COMPONENTS, GFX_RAYTRACING_PASS_DIRTY_TAGS, RenderComponent>(id,
            {desc.unique_id},
            {desc.name},
            {},
            {},
            {resources_ids, resources_active, {res::Status::eUnloaded}},
            {},
            {},
            {});

        // Добавить ссылку на предыдущий проход (если задан)
        if (desc.previous.has_value()) {
            ecs->add_components<ecs::PrevComponent>(id, {
                desc.previous.value(),
                ecs::EntityId::invalid()
            });
        }

        // Добавить ссылку на следующий проход (если задан)
        if (desc.next.has_value()) {
            ecs->add_components<ecs::NextComponent>(id, {
                desc.next.value(),
                ecs::EntityId::invalid()
            });
        }

        return ecs->as_view<RayTracingPassView>(id).value();
    }

    const UniqueId & RayTracingPassView::uid() {
        return get<ecs::UidComponent>().id;
    }

    const std::string & RayTracingPassView::name() {
        return get<ecs::NameComponent>().name;
    }

    const handles::ShaderProgram & RayTracingPassView::shader_program() const {
        return get<ShaderHandlesComponent>().shader_program;
    }

    ecs::EntityId RayTracingPassView::next_pass() const {
        if (engine()->ecs()->has<ecs::NextComponent>(id())) {
            return engine()->ecs()->get_component<ecs::NextComponent>(id()).entity;
        }
        return ecs::EntityId::invalid();
    }

    ecs::EntityId RayTracingPassView::prev_pass() const {
        if (engine()->ecs()->has<ecs::PrevComponent>(id())) {
            return engine()->ecs()->get_component<ecs::PrevComponent>(id()).entity;
        }
        return ecs::EntityId::invalid();
    }

    bool RayTracingPassView::is_ready() const {
        const auto e_id = id();
        const auto* ecs = engine()->ecs();

        return ecs->is_valid(e_id)
            && ecs->has<ShaderHandlesComponent, res::LoadedComponent>(e_id)
            && !ecs->has_any<DirtyHandlesComponent, ecs::DirtyStateComponent>(e_id);
    }

    bool RayTracingPassView::is_active() const {
        return engine()->ecs()->has<RenderComponent>(id());
    }

    bool RayTracingPassView::is_resources_requested() const {
        const auto e_id = id();
        const auto* ecs = engine()->ecs();
        return ecs->has_any<res::RequestComponent, res::LoadingComponent>(e_id);
    }

    void RayTracingPassView::set_name(const std::string &name) {
        get<ecs::NameComponent>().name = name;
    }

    void RayTracingPassView::set_shader_resource(const res::ResourceId &resource_id) const {
        constexpr auto res_index = static_cast<size_t>(eRayTracingPassShader);
        set_resource(resource_id, res_index);
        invalidate_handles();
    }

    void RayTracingPassView::destroy(const bool immediate) const {
        if (immediate) {
            engine()->ecs()->add_components_immediate<ecs::DestroyComponent>(id(), {});
        }else {
            engine()->ecs()->add_components<ecs::DestroyComponent>(id(), {});
        }
    }

    void RayTracingPassView::request_resources(const bool immediate) const {
        if (immediate) {
            engine()->ecs()->add_components_immediate<res::RequestComponent>(id(), {});
        }else {
            engine()->ecs()->add_components<res::RequestComponent>(id(), {});
        }
    }

    void RayTracingPassView::activate(const bool immediate) const {
        if (immediate) {
            engine()->ecs()->add_components_immediate<RenderComponent>(id(), {});
        }else {
            engine()->ecs()->add_components<RenderComponent>(id(), {});
        }
    }

    void RayTracingPassView::deactivate(const bool immediate) const {
        if (immediate) {
            engine()->ecs()->remove_components_immediate<RenderComponent>(id());
        }else {
            engine()->ecs()->remove_components<RenderComponent>(id());
        }
    }

    void RayTracingPassView::switch_activity(const bool immediate) const {
        if (engine()->ecs()->has<RenderComponent>(id())) {
            deactivate(immediate);
        }else {
            activate(immediate);
        }
    }

    void RayTracingPassView::invalidate_handles() const {
        engine()->ecs()->add_components<DirtyHandlesComponent>(id(), {});
    }

    void RayTracingPassView::set_resource(const res::ResourceId &resource_id, const size_t index) const
    {
        auto& [ids, active, statuses] = engine()->ecs()->get_component<res::ResourcesComponent>(id());
        assert(active[index] != false);

        if (resource_id == ids[index]) return;

        if (statuses[index] != res::Status::eUnloaded &&
            ids[index] != res::kInvalidResourceId)
        {
            engine()->res()->release(ids[index]);
            statuses[index] = res::Status::eUnloaded;
        }

        engine()->ecs()->remove_components<res::LoadedComponent>(id());

        ids[index] = resource_id;
        engine()->ecs()->add_components<res::RequestComponent>(id(), {});
    }
}
