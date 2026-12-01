#pragma once

#include <nasral/res/objects/mesh.h>
#include <assimp/Importer.hpp>
#include <assimp/scene.h>
#include <assimp/postprocess.h>

namespace nasral::res
{
    class MeshAssimpLoader final : public Mesh::Loader<Mesh::Data>
    {
    public:
        explicit MeshAssimpLoader(Manager* manager, const std::optional<LoadParams>& params = std::nullopt)
            : Loader(manager, params)
        {
            if (params.has_value()){
                assert(std::holds_alternative<MeshLoadParams>(params.value()) && "Wrong loading params");
            }else{
                set_params(MeshLoadParams{});
            }
        }

        std::optional<Mesh::Data> load([[maybe_unused]] const std::string_view& path) override
        {
            Assimp::Importer importer;

            // Загружать данные скелета
            bool load_skeleton_data = false;

            // Флаги пост-обработки (триангуляция, идентичные вершины)
            unsigned int flags
                = aiProcess_Triangulate
                | aiProcess_JoinIdenticalVertices;

            // Флаги пост-обработки (порядок обхода, генерация нормалей, генерация касательных)
            if (auto* lp = params<MeshLoadParams>()) {
                if (!lp->winding_order_ccw) {
                    flags |= aiProcess_FlipWindingOrder;
                }
                if (lp->generate_normals) {
                    flags |= aiProcess_GenSmoothNormals;
                }
                if (lp->generate_tangents) {
                    flags |= aiProcess_CalcTangentSpace;
                }
                if (lp->load_skeleton_data) {
                    flags |= aiProcess_LimitBoneWeights;
                    load_skeleton_data = true;
                }
            }

            // Загрузка сцены из файла
            const aiScene* scene = importer.ReadFile(path.data(), flags);
            if (!scene || scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE || !scene->mRootNode) {
                set_error(Error::eLoadingFailed);
                return std::nullopt;
            }

            // Сцена должна содержать meshes
            if (!scene->HasMeshes()){
                set_error(Error::eBadFormat);
                return std::nullopt;
            }

            // =========================================================================
            // 1. ПОСТРОЕНИЕ ДЕРЕВА СКЕЛЕТА
            // =========================================================================
            gfx::MeshSkeletonDesc skeleton_desc = {};
            std::unordered_map<const aiNode*, uint32_t> node_to_desc_bone;

            if (load_skeleton_data)
            {
                // Список узлов, участвующих в скелете (кости и их предки)
                std::unordered_set<const aiNode*> relevant_nodes;
                // Уникальные кости (узел -> inverse bind matrix)
                std::unordered_map<const aiNode*, glm::mat4> unique_bones;

                // Сбор уникальных костей со всех мешей сцены
                for (unsigned int mesh_idx = 0; mesh_idx < scene->mNumMeshes; mesh_idx++)
                {
                    const aiMesh* mesh = scene->mMeshes[mesh_idx];
                    if (!mesh->HasBones()) continue;

                    for (uint32_t b_idx = 0; b_idx < mesh->mNumBones; b_idx++)
                    {
                        const auto* bone = mesh->mBones[b_idx];
                        const aiNode* node = bone->mNode ? bone->mNode : scene->mRootNode->FindNode(bone->mName);
                        if (!node) continue;

                        if (unique_bones.find(node) == unique_bones.end()) {
                            unique_bones[node] = glm::transpose(glm::make_mat4(&bone->mOffsetMatrix.a1));
                        }

                        const aiNode* curr = node;
                        while (curr != nullptr) {
                            relevant_nodes.insert(curr);
                            curr = curr->mParent;
                        }
                    }
                }

                // Единый топологический обход дерева сцены
                if (!unique_bones.empty())
                {
                    std::function<void(const aiNode*, int32_t)> parse_skeleton_branch = [&](const aiNode* node, const int32_t parent_idx) -> void
                    {
                        if (!node || relevant_nodes.find(node) == relevant_nodes.end()) {
                            return;
                        }

                        const auto node_index = static_cast<uint32_t>(skeleton_desc.nodes.size());

                        skeleton_desc.nodes.push_back(gfx::MeshSkeletonNodeDesc{
                            node->mName.C_Str(),
                            parent_idx,
                            glm::transpose(glm::make_mat4(&node->mTransformation.a1))
                        });

                        // Если узел является костью
                        if (const auto it = unique_bones.find(node); it != unique_bones.end())
                        {
                            const auto desc_bone_index = static_cast<uint32_t>(skeleton_desc.bones.size());
                            skeleton_desc.bones.push_back(gfx::MeshSkeletonBoneDesc{
                                node_index,
                                it->second
                            });
                            node_to_desc_bone[node] = desc_bone_index;
                        }

                        for (uint32_t i = 0; i < node->mNumChildren; i++) {
                            parse_skeleton_branch(node->mChildren[i], static_cast<int32_t>(node_index));
                        }
                    };

                    parse_skeleton_branch(scene->mRootNode, -1);
                }
            }

            // =========================================================================
            // 2. СБОР ВЕРШИН, ИНДЕКСОВ И ВЕСОВ
            // =========================================================================
            std::map<uint32_t, std::vector<uint32_t>> material_indices_map;
            std::vector<gfx::Vertex> vertices;

            // Вспомогательная функция добавления веса кости к вершине
            auto add_bone_weight = [](gfx::Vertex& vertex, uint32_t bone_id, float weight)
            {
                for (int i = 0; i < 4; ++i) {
                    if (vertex.bone_weights[i] == 0.0f) {
                        vertex.bone_indices[i] = bone_id;
                        vertex.bone_weights[i] = weight;
                        return;
                    }
                }

                // Если все 4 слота заняты, заменяем минимальный вес, если новый вес больше
                int min_slot = 0;
                for (int i = 1; i < 4; ++i) {
                    if (vertex.bone_weights[i] < vertex.bone_weights[min_slot]) {
                        min_slot = i;
                    }
                }
                if (weight > vertex.bone_weights[min_slot]) {
                    vertex.bone_indices[min_slot] = bone_id;
                    vertex.bone_weights[min_slot] = weight;
                }
            };

            // Проход по всем mesh-ам
            for (unsigned int mesh_idx = 0; mesh_idx < scene->mNumMeshes; mesh_idx++)
            {
                const aiMesh* mesh = scene->mMeshes[mesh_idx];
                if (!mesh->HasPositions() || !mesh->HasFaces()){
                    continue;
                }

                const auto vertex_offset = static_cast<uint32_t>(vertices.size());
                vertices.reserve(vertices.size() + mesh->mNumVertices);

                // Добавить вершины
                for (unsigned int vtx_idx = 0; vtx_idx < mesh->mNumVertices; vtx_idx++)
                {
                    gfx::Vertex vertex = {};

                    vertex.pos = glm::vec3(
                        mesh->mVertices[vtx_idx].x,
                        mesh->mVertices[vtx_idx].y,
                        mesh->mVertices[vtx_idx].z);

                    vertex.normal = glm::vec3(
                        mesh->mNormals[vtx_idx].x,
                        mesh->mNormals[vtx_idx].y,
                        mesh->mNormals[vtx_idx].z);

                    if (mesh->HasTextureCoords(0)){
                        vertex.uv = glm::vec2(
                            mesh->mTextureCoords[0][vtx_idx].x,
                            mesh->mTextureCoords[0][vtx_idx].y);
                    }else{
                        vertex.uv = glm::vec2(0.0f, 0.0f);
                    }

                    if (mesh->HasVertexColors(0)){
                        vertex.color = glm::vec4(
                            mesh->mColors[0][vtx_idx].r,
                            mesh->mColors[0][vtx_idx].g,
                            mesh->mColors[0][vtx_idx].b,
                            1.0f);
                    }else{
                        vertex.color = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
                    }

                    vertices.push_back(vertex);
                }

                // Привязать веса костей к добавленным вершинам текущего меша
                if (load_skeleton_data && mesh->HasBones() && !node_to_desc_bone.empty())
                {
                    for (uint32_t b_idx = 0; b_idx < mesh->mNumBones; b_idx++)
                    {
                        const auto* bone = mesh->mBones[b_idx];
                        const aiNode* node = bone->mNode ? bone->mNode : scene->mRootNode->FindNode(bone->mName);
                        if (!node) continue;

                        auto it = node_to_desc_bone.find(node);
                        if (it == node_to_desc_bone.end()) continue;

                        const uint32_t desc_bone_index = it->second;

                        for (size_t w_idx = 0; w_idx < bone->mNumWeights; w_idx++)
                        {
                            const auto& weight = bone->mWeights[w_idx];
                            const uint32_t global_vtx_idx = vertex_offset + weight.mVertexId;
                            add_bone_weight(vertices[global_vtx_idx], desc_bone_index, weight.mWeight);
                        }
                    }

                    // Нормализация весов для вершин текущего меша (сумма = 1.0f)
                    for (size_t v_idx = vertex_offset; v_idx < vertices.size(); v_idx++)
                    {
                        auto& vertex = vertices[v_idx];
                        float sum = vertex.bone_weights.x + vertex.bone_weights.y + vertex.bone_weights.z + vertex.bone_weights.w;
                        if (sum > 0.0f) {
                            vertex.bone_weights /= sum;
                        }
                    }
                }

                // Собрать индексы с учетом offset вершин
                std::vector<uint32_t> local_indices;
                local_indices.reserve(mesh->mNumFaces * 3);
                for (unsigned int face_idx = 0; face_idx < mesh->mNumFaces; face_idx++){
                    const aiFace& face = mesh->mFaces[face_idx];
                    if (face.mNumIndices != 3){
                        set_error(Error::eBadFormat);
                        return std::nullopt;
                    }

                    for (unsigned int idx = 0; idx < face.mNumIndices; idx++){
                        local_indices.push_back(vertex_offset + face.mIndices[idx]);
                    }
                }

                // Добавить в группу по материалу
                material_indices_map[mesh->mMaterialIndex].insert(
                    material_indices_map[mesh->mMaterialIndex].end(),
                    local_indices.begin(),
                    local_indices.end());
            }

            if (vertices.empty()){
                set_error(Error::eBadFormat);
                return std::nullopt;
            }

            // =========================================================================
            // 3. СБОРКА ИТОГОВЫХ SURFACES И ИНДЕКСОВ
            // =========================================================================
            std::vector<uint32_t> indices;
            std::vector<Mesh::Surface> surfaces;
            uint32_t current_offset = 0;
            for (const auto& [mat_idx, mat_indices] : material_indices_map) {
                if (!mat_indices.empty()) {
                    surfaces.push_back({
                        current_offset,
                        static_cast<uint32_t>(mat_indices.size()),
                        mat_idx
                    });
                    indices.insert(indices.end(), mat_indices.begin(), mat_indices.end());
                    current_offset += static_cast<uint32_t>(mat_indices.size());
                }
            }

            set_error(Error::eNone);
            return std::optional{Mesh::Data{
                std::move(vertices),
                std::move(indices),
                std::move(surfaces),
                std::move(skeleton_desc)}
            };
        }
    };
}