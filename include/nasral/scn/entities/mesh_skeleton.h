#pragma once

#include <nasral/ecs/entity_view.h>
#include <nasral/scn/entities/node.h>
#include <nasral/scn/components.h>
#include <nasral/res/components.h>
#include <nasral/gfx/components.h>

#define SCN_MESH_SKELETON_COMPONENTS \
    scn::MeshSkeletonComponent, \
    res::ResourcesComponent, \
    gfx::UniformIndexComponent, \
    gfx::RenderComponent

#define SCN_MESH_SKELETON_STATIC_COMPONENTS \
    gfx::DirtyUnformComponent

#define SCN_MESH_SKELETON_DYNAMIC_COMPONENTS \
    gfx::UniformStateComponent

namespace nasral::scn
{
    class MeshSkeletonView : public ecs::EntityView<SCN_MESH_SKELETON_COMPONENTS>
    {
    public:
        using EntityView::EntityView;

        enum class ResIndices : size_t
        {
            eMesh = 0,
        };

        static MeshSkeletonView setup(ecs::Manager* ecs
            , const ecs::EntityId& id
            , const NodeDesc& desc);

        [[nodiscard]] const res::ResourceId& mesh_resource() const;
        [[nodiscard]] const res::Status& mesh_resource_status() const;
        [[nodiscard]] bool is_dynamic() const;

        void set_mesh_resource(const res::ResourceId& resource_id) const;
        void reset_mesh_resource() const;

        void invalidate_ubo() const;
        void set_skeleton_data(const gfx::MeshSkeletonDesc& desc);

    private:
        void recalculate_skinning_matrices();
    };

    template<>
    struct NodeSpawner<MeshSkeletonView>
    {
        static std::optional<MeshSkeletonView> spawn(ecs::Manager* ecs, const NodeDesc& desc)
        {
            const auto entity = ecs->spawn();
            NodeView::setup(ecs, entity, desc);
            return MeshSkeletonView::setup(ecs, entity, desc);
        }
    };
}
