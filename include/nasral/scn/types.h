#pragma once

#include <nasral/common/types.h>
#include <nasral/gfx/types.h>
#include <nasral/ecs/entity.h>
#include <glm/glm.hpp>

namespace nasral::scn
{
    enum class NodeType : uint32_t
    {
        eDummy = 0,
        eSpatial,
        eCamera,
        eMesh,
        eMeshSkeleton,
        eSprite,
        eLight,
        TOTAL
    };

    struct NodeDesc
    {
        UniqueId unique_id = {};
        NodeType type = NodeType::eDummy;
        std::string name = {};

        struct
        {
            glm::vec3 position = {1.0f, 1.0f, 1.0f};
            glm::vec3 rotation = {0.0f, 0.0f, 0.0f};
            glm::vec3 scale = {1.0f, 1.0f, 1.0f};
        } spatial = {};

        struct
        {
            gfx::ViewType type = gfx::ViewType::ePerspective;
            glm::float32_t fov = 90.0f;
            glm::float32_t aspect = 1.0f;
            glm::float32_t near = 0.1f;
            glm::float32_t far = 1000.0f;
        } camera = {};

        struct
        {
            bool dynamic = false;
            bool is_active = true;
            gfx::LightType type = gfx::LightType::ePointLight;
            glm::float32_t intensity = 1.0f;
            glm::float32_t radius = 1.0f;
            glm::float32 quadratic = 0.1f;
            glm::vec4 color = glm::vec4(1.0f);
            glm::float32 cutoff_angle_in = 40.0f;
            glm::float32 cutoff_angle_out = 45.0f;
        } light = {};

        struct
        {
            bool dynamic = false;
            std::vector<UniqueId> materials;
            std::string mesh_path = {};
            std::optional<UniqueId> skeleton = std::nullopt;
        } mesh = {};

        struct
        {
            bool dynamic = false;
            std::string mesh_path = {};
        } skeleton = {};
    };

    template<typename ViewType>
    struct NodeSpawner;

    struct Config
    {
        uint32_t initial_node_count = 100;
    };
}
