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
                ecs::RefsCountComponent{},
                gfx::UniformStateComponent{true} // Динамический тег
            );
        } else {
            ecs->add_components_immediate(id,
                std::move(skel_c),
                res_c,
                ubo_c,
                gfx::RenderComponent{},
                ecs::RefsCountComponent{},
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

    bool MeshSkeletonView::is_ready() const
    {
        const auto* ecs = engine()->ecs();
        return ecs->is_valid(id())
            && ecs->has<res::LoadedComponent>(id())
            && mesh_resource_status() == res::Status::eLoaded;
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
        // Компонент скелета меша
        auto&[
            nodes,
            bones,
            local_transforms,
            skinning_transforms,
            node_count,
            bone_count] = get<MeshSkeletonComponent>();

        // Количество узлов и костей
        node_count = std::min(static_cast<uint32_t>(desc.nodes.size()), gfx::kMaxMeshSkeletonNodes);
        for (size_t i = 0; i < node_count; ++i) {
            nodes[i] = desc.nodes[i];
            local_transforms[i] = desc.nodes[i].bind_local_transform;
        }

        // Количество костей (влияющих на вершины меша)
        bone_count = std::min(static_cast<uint32_t>(desc.bones.size()), gfx::kMaxMeshSkeletonBones);
        for (size_t i = 0; i < bone_count; ++i) {
            bones[i] = desc.bones[i];
        }

        recalculate_skinning_matrices();
        invalidate_ubo();
    }

    void MeshSkeletonView::recalculate_skinning_matrices()
    {
        // Компонент скелета меша
        auto&[
            nodes,
            bones,
            local_transforms,
            skinning_transforms,
            node_count,
            bone_count] = get<MeshSkeletonComponent>();

        if (node_count == 0 || bone_count == 0) {
            return;
        }

        // Буфер глобальных матриц для всех узлов скелета (4 КБ на стеке)
        std::array<glm::mat4, gfx::kMaxMeshSkeletonNodes> global_transforms{};

        // Линейный проход по узлам для вычисления их глобальных трансформаций.
        // Так как узлы топологически отсортированы (родитель всегда идет раньше ребенка),
        // рекурсия не требуется.
        for (uint32_t i = 0; i < node_count; ++i)
        {
            // Если узел корневой — его глобальная матрица равна локальной
            if (const auto& node = nodes[i]; node.parent_index == -1) {
                global_transforms[i] = local_transforms[i];
            } else {
                assert(node.parent_index < static_cast<int32_t>(i) && "Invalid topological order of skeleton nodes");
                // Глобальная матрица родителя * локальная матрица текущего узла
                global_transforms[i] = global_transforms[node.parent_index] * local_transforms[i];
            }
        }

        // Вычисление итоговых матриц скиннинга для шейдера
        for (uint32_t b = 0; b < bone_count; ++b)
        {
            const auto& bone = bones[b];
            assert(bone.node_index < node_count && "Bone points to invalid node index");

            // Model Space (Bind Pose) -> Local Bone Space -> Model Space (Current Pose)
            skinning_transforms[b] = global_transforms[bone.node_index] * bone.inverse_bind_matrix;
        }
    }
}
