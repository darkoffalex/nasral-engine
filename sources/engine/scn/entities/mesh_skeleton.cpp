#include "pch.h"
#include <algorithm>
#include <nasral/scn/entities/mesh_skeleton.h>
#include <nasral/ecs/utils.h>
#include <nasral/res/manager.h>
#include <nasral/engine.h>

namespace nasral::scn
{
    MeshSkeletonView MeshSkeletonView::setup(ecs::Manager* ecs,
        const ecs::EntityId& id,
        const NodeDesc& desc)
    {
        auto* gfx = ecs->engine()->gfx();
        auto* res = ecs->engine()->res();

        // Подготовка ресурсов геометрии
        res::ResourcesComponent res_c = {};
        const auto fallback = res->find(res::kBuiltinMeshCube).value_or(res::kInvalidResourceId);
        constexpr auto res_index = static_cast<size_t>(ResIndices::eMesh);
        res_c.ids[res_index] = res->find(desc.skeleton.mesh_path).value_or(fallback);
        res_c.active[res_index] = true;
        res_c.statuses[res_index] = res::Status::eUnloaded;

        MeshSkeletonComponent skel_c = {};

        // Выделение слота UBO скелета
        gfx::UniformIndexComponent ubo_c{gfx->mesh_skeleton_ubo_ids().acquire()};

        // Добавляем ровно свои компоненты одной операцией (без лишних перестановок в архетипах)
        if (desc.skeleton.dynamic) {
            ecs->add_components_immediate(id,
                std::move(skel_c),
                res_c,
                ubo_c,
                gfx::RenderComponent{},
                gfx::UniformStateComponent{true} // Динамический тег
            );
        } else {
            ecs->add_components_immediate(id,
                std::move(skel_c),
                res_c,
                ubo_c,
                gfx::RenderComponent{},
                gfx::DirtyUnformComponent{} // Статический тег
            );
        }

        return ecs->as_view<MeshSkeletonView>(id).value();
    }

    const res::ResourceId& MeshSkeletonView::mesh_resource() const
    {
        return get<res::ResourcesComponent>().ids[static_cast<size_t>(ResIndices::eMesh)];
    }

    const res::Status& MeshSkeletonView::mesh_resource_status() const
    {
        return get<res::ResourcesComponent>().statuses[static_cast<size_t>(ResIndices::eMesh)];
    }

    bool MeshSkeletonView::is_dynamic() const
    {
        return subsystem()->has<gfx::UniformStateComponent>(id());
    }

    void MeshSkeletonView::set_mesh_resource(const res::ResourceId& resource_id) const
    {
        // Индекс ресурса меша
        constexpr auto res_index = static_cast<size_t>(ResIndices::eMesh);

        // Компонент ресурсов
        auto& [ids, active, statuses] = engine()->ecs()->get_component<res::ResourcesComponent>(id());
        assert(active[res_index] != false);

        // Если нет изменений
        if (resource_id == ids[res_index]) return;

        // Если ресурс загружался и он валиден - освобождение
        if (statuses[res_index] != res::Status::eUnloaded &&
            ids[res_index] != res::kInvalidResourceId)
        {
            engine()->res()->release(ids[res_index]);
            statuses[res_index] = res::Status::eUnloaded;
        }

        // Задать новый и запросить
        ids[res_index] = resource_id;
        engine()->ecs()->add_components<res::RequestComponent>(id(), {});
    }

    void MeshSkeletonView::reset_mesh_resource() const
    {
        // Индекс ресурса меша
        constexpr auto res_index = static_cast<size_t>(ResIndices::eMesh);

        // Компонент ресурсов
        auto& [ids, active, statuses] = engine()->ecs()->get_component<res::ResourcesComponent>(id());
        assert(active[res_index] != false);

        // Если ресурс загружался и он валиден - освобождение
        if (statuses[res_index] != res::Status::eUnloaded &&
            ids[res_index] != res::kInvalidResourceId)
        {
            engine()->res()->release(ids[res_index]);
            statuses[res_index] = res::Status::eUnloaded;
        }
    }

    void MeshSkeletonView::invalidate_ubo() const
    {
        if (is_dynamic()){
            auto [ubo_state] = engine()->ecs()->get_components<gfx::UniformStateComponent>(id());
            ubo_state.is_dirty = true;
        }
        else if (!engine()->ecs()->has<gfx::DirtyUnformComponent>(id())){
            engine()->ecs()->add_components<gfx::DirtyUnformComponent>(id(), {});
        }
    }

    void MeshSkeletonView::set_skeleton_data(const gfx::MeshSkeletonDesc& desc)
    {
        auto&[
            nodes,
            bones,
            node_count,
            bone_count] = get<MeshSkeletonComponent>();

        node_count = std::min(static_cast<uint32_t>(desc.nodes.size()), gfx::kMaxMeshSkeletonNodes);
        for (size_t i = 0; i < node_count; ++i) {
            nodes[i] = desc.nodes[i];
        }
        bone_count = std::min(static_cast<uint32_t>(desc.bones.size()), gfx::kMaxMeshSkeletonBones);
        for (size_t i = 0; i < bone_count; ++i) {
            bones[i] = desc.bones[i];
        }
        invalidate_ubo();
    }
}
