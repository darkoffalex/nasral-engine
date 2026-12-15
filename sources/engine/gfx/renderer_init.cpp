#include "pch.h"
#include <nasral/gfx/renderer.h>
#include <nasral/gfx/renderer_defs.h>
#include <nasral/engine.h>
#include <nasral/log/loggable.h>
#include <nasral/gfx/utils.h>

namespace nasral::gfx
{
    /**
     * @brief Инициализирует Vulkan Instance — корневой объект Vulkan.
     * @details Назначение Instance: регистрация в драйвере, выбор расширений/слоёв и точка входа к Surface/Device.
     */
    void Renderer::init_vk_instance()
    {
        // Требуемые расширения и слои
        std::vector<const char*> req_extensions = config().surface_provider->extensions();
        std::vector<const char*> req_layers = {};

        // Если нужна валидация
        if (config().enable_validation_layers){
            req_extensions.push_back(VK_EXT_DEBUG_REPORT_EXTENSION_NAME);
            req_layers.push_back("VK_LAYER_KHRONOS_validation");
        }

        // Информация о приложении
        const auto app_info = vk::ApplicationInfo()
            .setPApplicationName(config().app_name.c_str())
            .setPEngineName(config().engine_name.c_str())
            .setApiVersion(VK_API_VERSION_1_4)
            .setApplicationVersion(kVkAppVersion)
            .setEngineVersion(kVkEngineVersion);

        // Создать сущность Vulkan
        vk_instance_ = vk::createInstanceUnique(vk::InstanceCreateInfo()
            .setPEnabledExtensionNames(req_extensions)
            .setPEnabledLayerNames(req_layers)
            .setPApplicationInfo(&app_info));
    }

    /**
     * @brief Инициализация загрузчика функций Vulkan
     * @details DispatchLoaderDynamic загружает указатели на функции Vulkan в runtime. Это нужно, поскольку
     * многие вызовы (особенно расширения и функции уровня instance/устройства) не доступны статически и
     * должны получаться через vkGetInstanceProcAddr. Здесь мы создаём загрузчик из текущего Instance и
     * функции получения адресов из config_.pfn_vk_get_proc_addr и затем инициализируем
     */
    void Renderer::init_vk_loader()
    {
        assert(vk_instance_ && "Vulkan instance is not initialized");

        vk_loader_ = vk::detail::DispatchLoaderDynamic(vk_instance_.get(), config().pfn_vk_get_proc_addr);
        vk_loader_.init(vk_instance_.get());
    }

    /**
     * @brief Включает DebugReportCallback для сообщений от слоёв валидации.
     * @details Слои валидации помогают находить проблемы в runtime во время разработки. Используется только при
     * config_.enable_validation_layers. Создаёт объект vk::DebugReportCallbackEXT с флагами eError|eWarning
     * и callback функцией vk_debug_report_callback. Callback получает предупреждения/ошибки от драйвера и слоёв,
     * а мы передаём engine()->logger() как pUserData для логирования. Требует валидного vk_instance_ и загрузчика
     * vk_loader_ (функции берутся через vkGetInstanceProcAddr).
     */
    void Renderer::init_vk_debug_callback()
    {
        assert(vk_instance_ && "Vulkan instance is not initialized");

        if (!config().enable_validation_layers){
            return;
        }

        // Используем метод vk_debug_report_callback для логирования предупреждений и ошибок от слоев.
        // Передаем engine()->logger() как пользовательский указатель (для логирования).
        const auto info = vk::DebugReportCallbackCreateInfoEXT()
                .setFlags(vk::DebugReportFlagBitsEXT::eError|vk::DebugReportFlagBitsEXT::eWarning)
                .setPfnCallback(reinterpret_cast<vk::PFN_DebugReportCallbackEXT>(vk_debug_report_callback))
                .setPUserData(engine()->logger());

        // Создать debug report callback объект
        vk_debug_callback_ = vk_instance_->createDebugReportCallbackEXTUnique(
            info,
            nullptr,
            vk_loader_);
    }

    /**
     * @brief Инициализирует поверхность вывода (SurfaceKHR) для связки Vulkan с оконной системой.
     * @details Поверхность — WSI-объект, через который изображения из Vulkan показываются в окне.
     * Она создаётся вне renderer (на стороне приложения) через surface_provider->create_surface(*vk_instance_).
     * Здесь мы принимаем «сырой» vk::SurfaceKHR от провайдера и оборачиваем его в vk::UniqueSurfaceKHR,
     * указав корректный удалитель, связанный с текущим vk_instance_. Поверхность далее используется для
     * выбора совместимого устройства/очередей и при создании swap chain.
     */
    void Renderer::init_vk_surface()
    {
        // Поверхность создается вне системы рендеринга (на стороне приложения, например, при помощи GLFW)
        const vk::SurfaceKHR surface = config().surface_provider->create_surface(*vk_instance_);

        // Поскольку был создан "голый" handler, нужно обернуть его в unique pointer
        // Также нужно предоставить функтор удаления (второй аргумент, используем стандартный)
        vk_surface_ = vk::UniqueSurfaceKHR(
            surface,
            ::vk::detail::ObjectDestroy<::vk::Instance, vk::detail::DispatchLoaderStatic>(vk_instance_.get()));
    }

    /**
     * @brief Инициализирует логическое устройство через обёртку vk::utils::Device.
     * @details Используется RAII‑обёртка vk::utils::Device: она выбирает совместимое физическое устройство,
     * формирует очереди, включает нужные расширения и создаёт VkDevice. Здесь мы запрашиваем две группы очередей:
     * - eGraphicsAndPresent: 2 графические очереди с показом (рендер и показ + отдельная очередь для загрузок).
     * - eTransfer: 1 очередь переноса для асинхронных копирований/аллокаций.
     * Разделение позволяет загружать/переносить ресурсы, не блокируя выполнение рендеринга и показа.
     * Также передаются требуемые расширения: VK_KHR_swapchain, VK_KHR_dedicated_allocation, EXT_descriptor_indexing.
     */
    void Renderer::init_vk_device()
    {
        assert(vk_instance_ && "Vulkan instance is not initialized");
        assert(vk_surface_ && "Vulkan surface is not initialized");

        // Требуемые расширения (поддержка своп-чейна и выделенных аллокаций памяти)
        const std::vector req_extensions{
            VK_KHR_SWAPCHAIN_EXTENSION_NAME,
            VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME,
            VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME,
            VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME,
            VK_EXT_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_EXTENSION_NAME,

            // Трассировка лучей
            VK_KHR_RAY_QUERY_EXTENSION_NAME,
            VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
            VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
            VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
            VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME
        };

        // Требования к очередям команд у устройства
        // Первая группа содержит 2 графические очереди (рендеринг и операции загрузки текстур)
        // Вторая группа содержит 1 очередь команд переноса данных (загрузка ресурсов)
        EnumArray<CmdGroupType, vk::utils::Device::QueueGroupRequest> queue_request;
        queue_request[CmdGroupType::eGraphicsAndPresent] = vk::utils::Device::QueueGroupRequest::graphics(2, true);
        queue_request[CmdGroupType::eTransfer] = vk::utils::Device::QueueGroupRequest::transfer(1);
        auto queue_request_v = to_vec(queue_request, 2);

        // Создать устройство
        vk_device_ = std::make_unique<vk::utils::Device>(
            vk_instance_,
            vk_surface_,
            queue_request_v,
            req_extensions);

        vk_loader_.init(vk_device_->logical_device());
    }

    /**
     * @brief Создаёт swap chain — очередь изображений для показа на экране.
     * @details Смысл swap chain: хранит несколько изображений (двойная/тройная буферизация),
     * которые по очереди заполняются renderer'ом и представляются на поверхность.
     * Здесь проверяем поддержку формата/цвет-пространства, нужного present mode и
     * допустимого числа изображений. Далее формируем vk::SwapchainCreateInfoKHR:
     * - setMinImageCount(config_.swap_chain_images) в пределах min/max драйвера;
     * - формат и цвет-пространство берутся из config_ (SurfaceFormatKHR);
     * - размер равен capabilities.currentExtent (размер поверхности);
     * - usage = eColorAttachment, arrayLayers = 1;
     * - sharingMode: eExclusive, либо eConcurrent если разные семейства очередей;
     * - preTransform = currentTransform, clipped = true;
     * - oldSwapchain передаём при пересоздании (для корректного владения ресурсами).
     */
    void Renderer::init_vk_swap_chain()
    {
        assert(vk_instance_ && "Vulkan instance is not initialized");
        assert(vk_surface_ && "Vulkan surface is not initialized");
        assert(vk_device_ && "Vulkan device is not initialized");

        // Проверка формата поверхности
        const vk::SurfaceFormatKHR surface_format = {config().present_color_format, config().present_color_space};
        if (!vk_device_->surface_supports_format(surface_format, vk_surface_)){
            throw std::runtime_error("Color format is not supported by the device");
        }

        // Проверка поддержки нужного кол-ва изображений
        const auto surface_capabilities = vk_device_->physical_device().getSurfaceCapabilitiesKHR(*vk_surface_);
        uint32_t image_count = config().swap_chain_images;

        const auto min_count = surface_capabilities.minImageCount;
        const auto max_count = std::min(surface_capabilities.maxImageCount, kMaxSwapChainImages);

        if (image_count < min_count){
            image_count = surface_capabilities.minImageCount;
        }
        if (max_count != 0 && image_count > surface_capabilities.maxImageCount){
            image_count = surface_capabilities.maxImageCount;
        }

        // Выбор composite alpha
        if (!(surface_capabilities.supportedCompositeAlpha & config().composite_alpha)){
            throw std::runtime_error("Composite alpha mode is not supported by surface");
        }

        // Проверка поддержки нужного режима представления (показа)
        const auto present_modes = vk_device_->physical_device().getSurfacePresentModesKHR(*vk_surface_);
        if (std::find(present_modes.begin(), present_modes.end(), config().present_mode) == present_modes.end()){
            throw std::runtime_error("Present mode is not supported by the surface");
        }

        // Старый swap-chain (может быть нужен в случае пере-создания)
        const vk::SwapchainKHR old_swap_chain = vk_swap_chain_ ? *vk_swap_chain_ : nullptr;

        // Индексы семейств очередей рендеринга и показа
        // На текущий момент выделяется одна группа очередей с поддержкой обеих команд (одно семейство)
        const std::vector family_indices = {
            vk_device_->queue_group(static_cast<size_t>(CmdGroupType::eGraphicsAndPresent)).family_index.value(),
        };

        // Используется ли одно и то же семейство для показа и рендеринга
        bool same_family = true;
        for (const auto& queue_family_index : family_indices){
            if (queue_family_index != family_indices[0]){
                same_family = false;
                break;
            }
        }

        // Инициализация swap chain
        auto create_info = vk::SwapchainCreateInfoKHR()
            .setSurface(vk_surface_.get())
            .setPresentMode(config().present_mode)
            .setMinImageCount(image_count)
            .setImageFormat(surface_format.format)
            .setImageColorSpace(surface_format.colorSpace)
            .setImageExtent(vk_device_->clamp_swapchain_extent(config().surface_provider->framebuffer_extent(), *vk_surface_))
            .setImageArrayLayers(1)
            .setImageUsage(vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst)
            .setImageSharingMode(same_family ? vk::SharingMode::eExclusive : vk::SharingMode::eConcurrent)
            .setPreTransform(surface_capabilities.currentTransform)
            .setCompositeAlpha(config().composite_alpha)
            .setClipped(true)
            .setOldSwapchain(old_swap_chain);

        if (!same_family){
            create_info.setQueueFamilyIndices(family_indices);
        }

        // Если swap chain уже существует - лишить владения указатель
        if (vk_swap_chain_){
            vk_swap_chain_.release();
        }

        // Создать новый swap chain
        vk_swap_chain_ = vk_device_->logical_device().createSwapchainKHRUnique(create_info);

        // Уничтожить старый swap chain
        if (old_swap_chain){
            vk_device_->logical_device().destroySwapchainKHR(old_swap_chain);
        }
    }

    void Renderer::init_vk_framebuffers()
    {
        assert(vk_instance_ && "Vulkan instance is not initialized");
        assert(vk_surface_ && "Vulkan surface is not initialized");
        assert(vk_device_ && "Vulkan device is not initialized");
        assert(vk_swap_chain_ && "Vulkan swap chain is not initialized");

        // Убеждаемся, что формат глубины поддерживается
        if (!vk_device_->supports_depth(config().offscreen_depth_format)) {
            throw std::runtime_error("Configured offscreen depth format is not supported");
        }

        // Убеждаемся, что формат глубины поддерживает необходимые фичи (eDepthStencilAttachment, eSampledImage)
        if (!vk_device_->supports_format_tiling_features(config().offscreen_depth_format,
            vk::FormatFeatureFlagBits::eDepthStencilAttachment |
            vk::FormatFeatureFlagBits::eSampledImage))
        {
            throw std::runtime_error("Configured offscreen depth format does not support required attachment sampling");
        }

        // Убеждаемся, что формат цветовых вложений поддерживает необходимые фичи
        if (!vk_device_->supports_format_tiling_features(config().offscreen_color_format,
            vk::FormatFeatureFlagBits::eColorAttachment |
            vk::FormatFeatureFlagBits::eSampledImage |
            vk::FormatFeatureFlagBits::eTransferSrc |
            vk::FormatFeatureFlagBits::eTransferDst |
            vk::FormatFeatureFlagBits::eBlitSrc |
            vk::FormatFeatureFlagBits::eBlitDst |
            vk::FormatFeatureFlagBits::eSampledImageFilterLinear |
            vk::FormatFeatureFlagBits::eStorageImage))
        {
            throw std::runtime_error("Configured offscreen color format does not support required image usage");
        }

        if (config().offscreen_color_format != vk::Format::eR16G16B16A16Sfloat) {
            throw std::runtime_error("Raytracing color output expects VK_FORMAT_R16G16B16A16_SFLOAT");
        }

        // Убеждаемся, что разрешение рендеринга не равно нулю
        const auto rendering_extent = rendering_resolution();
        const auto screen_fx_extent = screen_fx_resolution();
        const auto present_extent = output_resolution();
        if (rendering_extent.width == 0 || rendering_extent.height == 0 ||
            screen_fx_extent.width == 0 || screen_fx_extent.height == 0)
        {
            throw std::runtime_error("Rendering and output resolution must be non-zero");
        }

        // Для каждого кадра (in flight) и для каждого типа вложения кадра
        FOREACH_FRAME
        for (const auto type : magic_enum::enum_values<FrameAttachmentType>())
        {
            if (type == FrameAttachmentType::TOTAL) {
                continue;
            }

            // Является ли текущий тип вложения кадра типом глубины
            const bool is_depth = type == FrameAttachmentType::eDepth;
            // Формат вложения кадра
            const auto format = is_depth ? config().offscreen_depth_format : config().offscreen_color_format;
            // Аспект вложения кадра (с каким аспектом будет создаваться view)
            const auto aspect = frame_attachment_aspect(type, format);

            constexpr auto color_usage = vk::ImageUsageFlags(
                vk::ImageUsageFlagBits::eColorAttachment |
                vk::ImageUsageFlagBits::eSampled |
                vk::ImageUsageFlagBits::eTransferSrc |
                vk::ImageUsageFlagBits::eTransferDst);

            constexpr auto depth_usage = vk::ImageUsageFlags(
                vk::ImageUsageFlagBits::eDepthStencilAttachment |
                vk::ImageUsageFlagBits::eSampled);

            // Как используется вложение кадра
            auto usage = is_depth ? depth_usage : color_usage;
            if (type == FrameAttachmentType::eColor ||
                type == FrameAttachmentType::eGeometry ||
                type == FrameAttachmentType::eNormal) {
                usage |= vk::ImageUsageFlagBits::eStorage;
            }

            const bool is_screen_fx = (
                type == FrameAttachmentType::eBloom ||
                type == FrameAttachmentType::eAO ||
                type == FrameAttachmentType::eShadows ||
                type == FrameAttachmentType::eReflections ||
                type == FrameAttachmentType::eTemp1 ||
                type == FrameAttachmentType::eTemp2
            );
            const auto extent = is_screen_fx ? screen_fx_extent : rendering_extent;

            // Создание изображения для вложения кадра
            vk_offscreen_images_[type][FRAME] = std::make_unique<vk::utils::Image>(
                vk_device_.get(),
                vk::utils::Image::Type::e2D,
                format,
                vk::Extent3D(extent.width, extent.height, 1),
                usage,
                vk::ImageTiling::eOptimal,
                aspect,
                vk::MemoryPropertyFlagBits::eDeviceLocal,
                vk::ImageLayout::eUndefined,
                vk::SampleCountFlagBits::e1,
                is_depth ? 1u : 0);
        }
        END_FOREACH

        // Для каждого изображения (swap chain)
        const auto swap_chain_images = vk_device_->logical_device().getSwapchainImagesKHR(*vk_swap_chain_);
        assert(!swap_chain_images.empty());
        for (size_t i = 0; i < swap_chain_images.size(); ++i)
        {
            // Создание изображения для вложения кадра (на основе изображения swap chain)
            auto& image = swap_chain_images[i];
            vk_swap_chain_images_[i] = std::make_unique<vk::utils::Image>(
                vk_device_.get(),
                vk::utils::Image::Type::e2D,
                image,
                vk::Extent3D{present_extent.width, present_extent.height, 1u},
                config().present_color_format,
                vk::ImageAspectFlagBits::eColor,
                1u);
        }
    }

    /**
     * @brief Инициализирует макеты uniform’ов: pipeline layout и descriptor pool.
     * @details Используется обёртка vk::utils::UniformLayout: она создаёт descriptor pool, макеты наборов и
     * pipeline layout. Количество наборов (max_sets) и структура привязок должны соответствовать шейдерам, которые будут
     * использоваться. Pipeline layout далее применяется при создании ресурсов шейдерной программы (pipeline). Для разных
     * типов шейдерных программ могут быть разные макеты uniform’ов. На текущий момент создаём для:
     * - eRasterization — для шейдеров рендеринга геометрии через растеризатор
     * - eScreenSpace - для шейдеров пост-обработки (промежуточный проход)
     * - eScreenOutput - для шейдеров пост-обработки (последний проход, вывод на экран)
     */
    void Renderer::init_vk_uniform_layouts()
    {
        // eRasterization
        {
            std::vector<vk::utils::UniformLayout::SetLayoutInfo> set_layouts =
            {
                // set = 0: (eViewUBO)
                {
                    {
                        {
                            0,
                            1,
                            vk::DescriptorType::eUniformBuffer,
                            vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment
                        }
                    },
                    1
                },
                // set = 1: (eObjectUBOs)
                {
                    {
                        // Матрицы трансформации всех объектов
                        {0,1, vk::DescriptorType::eStorageBuffer, vk::ShaderStageFlagBits::eVertex},
                    },
                    1
                },
                // set = 2: (eMaterialUBOs)
                {
                    {
                        // Параметры Phong материала для всех объектов
                        {0,1, vk::DescriptorType::eStorageBuffer, vk::ShaderStageFlagBits::eFragment},
                        // Параметры PBR материала для всех объектов
                        {1,1, vk::DescriptorType::eStorageBuffer, vk::ShaderStageFlagBits::eFragment},
                    },
                    1
                },
                // set = 3: (eMaterialTextures)
                {
                    {
                        // Текстуры albedo/diffuse для всех материалов (Phong/PBR материал)
                        {
                            static_cast<uint32_t>(TextureType::eAlbedoColor),
                            kMaxMaterials,
                            vk::DescriptorType::eCombinedImageSampler,
                            vk::ShaderStageFlagBits::eFragment,
                            vk::DescriptorBindingFlagBitsEXT::ePartiallyBound | vk::DescriptorBindingFlagBitsEXT::eUpdateAfterBind
                        },
                        // Текстуры normal для всех материалов (Phong/PBR материал)
                        {
                            static_cast<uint32_t>(TextureType::eNormal),
                            kMaxMaterials,
                            vk::DescriptorType::eCombinedImageSampler,
                            vk::ShaderStageFlagBits::eFragment,
                            vk::DescriptorBindingFlagBitsEXT::ePartiallyBound | vk::DescriptorBindingFlagBitsEXT::eUpdateAfterBind
                        },
                        // Текстуры roughness/specular для всех материалов (Phong/PBR материал)
                        {
                            static_cast<uint32_t>(TextureType::eRoughOrSpec),
                            kMaxMaterials,
                            vk::DescriptorType::eCombinedImageSampler,
                            vk::ShaderStageFlagBits::eFragment,
                            vk::DescriptorBindingFlagBitsEXT::ePartiallyBound | vk::DescriptorBindingFlagBitsEXT::eUpdateAfterBind
                        },
                        // Текстуры displace для всех материалов (Phong/PBR материал)
                        {
                            static_cast<uint32_t>(TextureType::eHeight),
                            kMaxMaterials,
                            vk::DescriptorType::eCombinedImageSampler,
                            vk::ShaderStageFlagBits::eFragment,
                            vk::DescriptorBindingFlagBitsEXT::ePartiallyBound | vk::DescriptorBindingFlagBitsEXT::eUpdateAfterBind
                        },
                        // Текстуры metallic для всех материалов (Phong/PBR материал)
                        {
                            static_cast<uint32_t>(TextureType::eMetalOrReflect),
                            kMaxMaterials,
                            vk::DescriptorType::eCombinedImageSampler,
                            vk::ShaderStageFlagBits::eFragment,
                            vk::DescriptorBindingFlagBitsEXT::ePartiallyBound | vk::DescriptorBindingFlagBitsEXT::eUpdateAfterBind
                        },
                        // Текстуры ambient occlusion для всех материалов (PBR материал)
                        {
                            static_cast<uint32_t>(TextureType::eAO),
                            kMaxMaterials,
                            vk::DescriptorType::eCombinedImageSampler,
                            vk::ShaderStageFlagBits::eFragment,
                            vk::DescriptorBindingFlagBitsEXT::ePartiallyBound | vk::DescriptorBindingFlagBitsEXT::eUpdateAfterBind
                        },
                        // Текстуры emission для всех материалов (PBR материал)
                        {
                            static_cast<uint32_t>(TextureType::eEmission),
                            kMaxMaterials,
                            vk::DescriptorType::eCombinedImageSampler,
                            vk::ShaderStageFlagBits::eFragment,
                            vk::DescriptorBindingFlagBitsEXT::ePartiallyBound | vk::DescriptorBindingFlagBitsEXT::eUpdateAfterBind
                        },
                    },
                    1
                },
                // set = 4: (eLightUBOs)
                {
                    {
                        // Источники света (параметры источников)
                        {
                            0,
                            1,
                            vk::DescriptorType::eStorageBuffer,
                            vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment
                        },
                        // Индексы источников
                        {
                            1,
                            1,
                            vk::DescriptorType::eStorageBuffer,
                            vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment
                        }
                    },
                    1
                },
                // set = 5: (eRayTracingTLAS)
                {
                    {
                        // Структура ускорения верхнего уровня (для Ray Query)
                        {
                            0,
                            1,
                            vk::DescriptorType::eAccelerationStructureKHR,
                            vk::ShaderStageFlagBits::eAll
                        }
                    },
                    config().max_frames_in_flight
                }
            };

            // Push-константы layout-а растеризации
            std::vector push_constants{
                // Индекс объекта и индекс используемого материала
                vk::PushConstantRange()
                    .setStageFlags(vk::ShaderStageFlagBits::eVertex|vk::ShaderStageFlagBits::eFragment)
                    .setSize(sizeof(uint32_t) * 3)
                    .setOffset(0)
            };

            // Создать pipeline layout для растеризации
            vk_uniform_layouts_[ShaderProgramType::eRasterization] = std::make_unique<vk::utils::UniformLayout>(
                vk_device_,
                set_layouts,
                push_constants);
        }

        // eScreenSpace
        {
            // Описать макет набора uniform-ов для offscreen-текстур
            vk::utils::UniformLayout::SetLayoutInfo offscreen_tex_set = {};
            offscreen_tex_set.max_sets = config().max_frames_in_flight;

            // Для каждого типа экранной текстуры по дескриптору eCombinedImageSample
            for (const auto type : magic_enum::enum_values<FrameAttachmentType>()) {
                if (type == FrameAttachmentType::TOTAL) {
                    continue;
                }

                offscreen_tex_set.bindings.push_back({
                    static_cast<uint32_t>(type),
                    1,
                    vk::DescriptorType::eCombinedImageSampler,
                    vk::ShaderStageFlagBits::eFragment,
                    vk::DescriptorBindingFlagBitsEXT::ePartiallyBound
                });
            }

            std::vector set_layouts =
            {
                // set = 0: Текстуры кадровых буферов (eFrameTextures)
                offscreen_tex_set,
                // set = 1: eViewUBO (для трансформаций в пространство вида)
                {
                    {
                        {
                            0,
                            1,
                            vk::DescriptorType::eUniformBuffer,
                            vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment
                        }
                    },
                    1
                },
                // set = 2: eScreenPassUBOs (Настройки экранных эффектов)
                {
                    {
                        {
                            0,
                            1,
                            vk::DescriptorType::eStorageBuffer,
                            vk::ShaderStageFlagBits::eFragment
                        }
                    },
                    1
                }
            };

            // Push-константы layout-а пост-обработки
            std::vector push_constants{
                // Индекс прохода, шаг буфера настроек и флаги активных стадий
                vk::PushConstantRange()
                    .setStageFlags(vk::ShaderStageFlagBits::eVertex|vk::ShaderStageFlagBits::eFragment)
                    .setSize(sizeof(uint32_t) * 3)
                    .setOffset(0)
            };

            // Создать pipeline layout для этапов пост-обработки
            vk_uniform_layouts_[ShaderProgramType::eScreenPass] = std::make_unique<vk::utils::UniformLayout>(
                vk_device_,
                set_layouts,
                push_constants);
        }

        // eRaytracing
        {
            std::vector<vk::utils::UniformLayout::SetLayoutInfo> set_layouts =
            {
                // set = 0: (eViewUBO)
                {
                    {
                        // binding 0: Uniform-буфер камеры (матрицы вида и проекции)
                        {
                            0,
                            1,
                            vk::DescriptorType::eUniformBuffer,
                            vk::ShaderStageFlagBits::eRaygenKHR | vk::ShaderStageFlagBits::eClosestHitKHR | vk::ShaderStageFlagBits::eAnyHitKHR
                        }
                    },
                    1
                },
                // set = 1: (eObjectUBOs)
                {
                    {
                        {
                            0,
                            1,
                            vk::DescriptorType::eStorageBuffer,
                            vk::ShaderStageFlagBits::eClosestHitKHR
                        }
                    },
                    1
                },
                // set = 2: (eMaterialUBOs)
                {
                    {
                        {
                            0,
                            1,
                            vk::DescriptorType::eStorageBuffer,
                            vk::ShaderStageFlagBits::eClosestHitKHR
                        }
                    },
                    1
                },
                // set = 3: (eMaterialTextures)
                {
                    {
                        {
                            static_cast<uint32_t>(TextureType::eAlbedoColor),
                            kMaxMaterials,
                            vk::DescriptorType::eCombinedImageSampler,
                            vk::ShaderStageFlagBits::eClosestHitKHR,
                            vk::DescriptorBindingFlagBitsEXT::ePartiallyBound | vk::DescriptorBindingFlagBitsEXT::eUpdateAfterBind
                        },
                        {
                            static_cast<uint32_t>(TextureType::eNormal),
                            kMaxMaterials,
                            vk::DescriptorType::eCombinedImageSampler,
                            vk::ShaderStageFlagBits::eClosestHitKHR,
                            vk::DescriptorBindingFlagBitsEXT::ePartiallyBound | vk::DescriptorBindingFlagBitsEXT::eUpdateAfterBind
                        },
                        {
                            static_cast<uint32_t>(TextureType::eRoughOrSpec),
                            kMaxMaterials,
                            vk::DescriptorType::eCombinedImageSampler,
                            vk::ShaderStageFlagBits::eClosestHitKHR,
                            vk::DescriptorBindingFlagBitsEXT::ePartiallyBound | vk::DescriptorBindingFlagBitsEXT::eUpdateAfterBind
                        },
                        {
                            static_cast<uint32_t>(TextureType::eHeight),
                            kMaxMaterials,
                            vk::DescriptorType::eCombinedImageSampler,
                            vk::ShaderStageFlagBits::eClosestHitKHR,
                            vk::DescriptorBindingFlagBitsEXT::ePartiallyBound | vk::DescriptorBindingFlagBitsEXT::eUpdateAfterBind
                        },
                        {
                            static_cast<uint32_t>(TextureType::eMetalOrReflect),
                            kMaxMaterials,
                            vk::DescriptorType::eCombinedImageSampler,
                            vk::ShaderStageFlagBits::eClosestHitKHR,
                            vk::DescriptorBindingFlagBitsEXT::ePartiallyBound | vk::DescriptorBindingFlagBitsEXT::eUpdateAfterBind
                        },
                        {
                            static_cast<uint32_t>(TextureType::eAO),
                            kMaxMaterials,
                            vk::DescriptorType::eCombinedImageSampler,
                            vk::ShaderStageFlagBits::eClosestHitKHR,
                            vk::DescriptorBindingFlagBitsEXT::ePartiallyBound | vk::DescriptorBindingFlagBitsEXT::eUpdateAfterBind
                        },
                        {
                            static_cast<uint32_t>(TextureType::eEmission),
                            kMaxMaterials,
                            vk::DescriptorType::eCombinedImageSampler,
                            vk::ShaderStageFlagBits::eClosestHitKHR,
                            vk::DescriptorBindingFlagBitsEXT::ePartiallyBound | vk::DescriptorBindingFlagBitsEXT::eUpdateAfterBind
                        }
                    },
                    1
                },
                // set = 4: (eLightUBOs)
                {
                    {
                        {0, 1, vk::DescriptorType::eStorageBuffer, vk::ShaderStageFlagBits::eClosestHitKHR},
                        {1, 1, vk::DescriptorType::eStorageBuffer, vk::ShaderStageFlagBits::eClosestHitKHR}
                    },
                    1
                },
                // set = 5: (eRayTracingContext)
                {
                    {
                        // binding 0: TLAS (структура ускорения верхнего уровня для обхода сцены)
                        {0, 1, vk::DescriptorType::eAccelerationStructureKHR, vk::ShaderStageFlagBits::eRaygenKHR | vk::ShaderStageFlagBits::eClosestHitKHR},
                        // binding 1: Буфер описания геометрии мешей сцены (Scene Data / MeshGeometryInfo)
                        {1, 1, vk::DescriptorType::eStorageBuffer, vk::ShaderStageFlagBits::eRaygenKHR | vk::ShaderStageFlagBits::eClosestHitKHR},
                        // binding 2: Выходная текстура цвета (Color)
                        {2, 1, vk::DescriptorType::eStorageImage, vk::ShaderStageFlagBits::eRaygenKHR},
                        // binding 3: Выходная текстура позиций геометрии (Geometry)
                        {3, 1, vk::DescriptorType::eStorageImage, vk::ShaderStageFlagBits::eRaygenKHR},
                        // binding 4: Выходная текстура нормалей (Normal)
                        {4, 1, vk::DescriptorType::eStorageImage, vk::ShaderStageFlagBits::eRaygenKHR}
                    },
                    config().max_frames_in_flight
                }
            };

            std::vector push_constants{
                vk::PushConstantRange()
                    .setStageFlags(vk::ShaderStageFlagBits::eClosestHitKHR)
                    .setSize(sizeof(uint32_t))
                    .setOffset(0)
            };

            vk_uniform_layouts_[ShaderProgramType::eRaytracing] = std::make_unique<vk::utils::UniformLayout>(
                vk_device_,
                set_layouts,
                push_constants);
        }
    }

    /**
     * @brief Создаёт текстурные семплеры для материалов.
     * @details Семплеры задают способ выборки текстур (фильтрация, режим адресации, анизотропия) и далее
     * привязываются к текстурным дескрипторам (CombinedImageSampler в set=3 макета eBasicRasterization),
     * чтобы шейдеры могли корректно читать текстуры. Создаём варианты: eNearest, eNearestClamp, eLinear,
     * eLinearClamp, eAnisotropic, eAnisotropicClamp (последние используют возможности анизотропии GPU).
     */
    void Renderer::init_vk_texture_samplers()
    {
        assert(vk_instance_ && "Vulkan instance is not initialized");
        assert(vk_device_ && "Vulkan device is not initialized");

        auto& samplers = vk_texture_samplers_;
        const auto max_anisotropy = vk_device_->physical_device().getProperties().limits.maxSamplerAnisotropy;
        const bool anisotropy_supported = vk_device_->physical_device().getFeatures().samplerAnisotropy;

        // eNearest
        samplers[TextureSamplerType::eNearest] =
            vk_device_->logical_device().createSamplerUnique(
                vk::SamplerCreateInfo()
                .setMinFilter(vk::Filter::eNearest)
                .setMagFilter(vk::Filter::eNearest)
                .setMipmapMode(vk::SamplerMipmapMode::eNearest)
                .setMinLod(0.0f)
                .setMaxLod(VK_LOD_CLAMP_NONE)
                .setAddressModeU(vk::SamplerAddressMode::eRepeat)
                .setAddressModeV(vk::SamplerAddressMode::eRepeat)
                .setAddressModeW(vk::SamplerAddressMode::eRepeat)
                .setAnisotropyEnable(false)
                .setUnnormalizedCoordinates(false)
                .setCompareEnable(false)
            );

        // eNearestClamp
        samplers[TextureSamplerType::eNearestClamp] =
            vk_device_->logical_device().createSamplerUnique(
                vk::SamplerCreateInfo()
                .setMinFilter(vk::Filter::eNearest)
                .setMagFilter(vk::Filter::eNearest)
                .setMipmapMode(vk::SamplerMipmapMode::eNearest)
                .setMinLod(0.0f)
                .setMaxLod(VK_LOD_CLAMP_NONE)
                .setAddressModeU(vk::SamplerAddressMode::eClampToEdge)
                .setAddressModeV(vk::SamplerAddressMode::eClampToEdge)
                .setAddressModeW(vk::SamplerAddressMode::eClampToEdge)
                .setAnisotropyEnable(false)
                .setUnnormalizedCoordinates(false)
                .setCompareEnable(false)
            );

        // eLinear
        samplers[TextureSamplerType::eLinear] =
            vk_device_->logical_device().createSamplerUnique(
                vk::SamplerCreateInfo()
                .setMinFilter(vk::Filter::eLinear)
                .setMagFilter(vk::Filter::eLinear)
                .setMipmapMode(vk::SamplerMipmapMode::eLinear)
                .setMinLod(0.0f)
                .setMaxLod(VK_LOD_CLAMP_NONE)
                .setAddressModeU(vk::SamplerAddressMode::eRepeat)
                .setAddressModeV(vk::SamplerAddressMode::eRepeat)
                .setAddressModeW(vk::SamplerAddressMode::eRepeat)
                .setAnisotropyEnable(false)
                .setUnnormalizedCoordinates(false)
                .setCompareEnable(false)
            );

        // eLinearClamp
        samplers[TextureSamplerType::eLinearClamp] =
            vk_device_->logical_device().createSamplerUnique(
                vk::SamplerCreateInfo()
                .setMinFilter(vk::Filter::eLinear)
                .setMagFilter(vk::Filter::eLinear)
                .setMipmapMode(vk::SamplerMipmapMode::eLinear)
                .setMinLod(0.0f)
                .setMaxLod(VK_LOD_CLAMP_NONE)
                .setAddressModeU(vk::SamplerAddressMode::eClampToEdge)
                .setAddressModeV(vk::SamplerAddressMode::eClampToEdge)
                .setAddressModeW(vk::SamplerAddressMode::eClampToEdge)
                .setAnisotropyEnable(false)
                .setUnnormalizedCoordinates(false)
                .setCompareEnable(false)
            );

        // eAnisotropic
        samplers[TextureSamplerType::eAnisotropic] =
            vk_device_->logical_device().createSamplerUnique(
                vk::SamplerCreateInfo()
                .setMinFilter(vk::Filter::eLinear)
                .setMagFilter(vk::Filter::eLinear)
                .setMipmapMode(vk::SamplerMipmapMode::eLinear)
                .setMinLod(0.0f)
                .setMaxLod(VK_LOD_CLAMP_NONE)
                .setAddressModeU(vk::SamplerAddressMode::eRepeat)
                .setAddressModeV(vk::SamplerAddressMode::eRepeat)
                .setAddressModeW(vk::SamplerAddressMode::eRepeat)
                .setAnisotropyEnable(anisotropy_supported)
                .setMaxAnisotropy(anisotropy_supported ? max_anisotropy : 1.0f)
                .setUnnormalizedCoordinates(false)
                .setCompareEnable(false)
            );

        // eAnisotropicClamp
        samplers[TextureSamplerType::eAnisotropicClamp] =
            vk_device_->logical_device().createSamplerUnique(
                vk::SamplerCreateInfo()
                .setMinFilter(vk::Filter::eLinear)
                .setMagFilter(vk::Filter::eLinear)
                .setMipmapMode(vk::SamplerMipmapMode::eLinear)
                .setMinLod(0.0f)
                .setMaxLod(VK_LOD_CLAMP_NONE)
                .setAddressModeU(vk::SamplerAddressMode::eClampToEdge)
                .setAddressModeV(vk::SamplerAddressMode::eClampToEdge)
                .setAddressModeW(vk::SamplerAddressMode::eClampToEdge)
                .setAnisotropyEnable(anisotropy_supported)
                .setMaxAnisotropy(anisotropy_supported ? max_anisotropy : 1.0f)
                .setUnnormalizedCoordinates(false)
                .setCompareEnable(false)
            );
    }

    void Renderer::init_vk_screen_framebuffer_bindings()
    {
        // Текстурные семплеры должны быть готовы к этому этапу
        assert(vk_texture_samplers_[TextureSamplerType::eLinear] && "Linear clamp texture sampler is not initialized");
        assert(vk_texture_samplers_[TextureSamplerType::eNearest] && "Nearest texture sampler is not initialized");

        FOREACH_FRAME
        auto& set = vk_screen_d_sets_per_frame_[FRAME];
        std::array<vk::DescriptorImageInfo, static_cast<size_t>(FrameAttachmentType::TOTAL)> pp_image_infos{};
        std::array<vk::WriteDescriptorSet, static_cast<size_t>(FrameAttachmentType::TOTAL)> pp_writes{};

        for (auto type : magic_enum::enum_values<FrameAttachmentType>())
        {
            if (type == FrameAttachmentType::TOTAL)
                continue;

            auto& info = pp_image_infos[static_cast<uint32_t>(type)];
            auto& write = pp_writes[static_cast<uint32_t>(type)];

            const auto sampler_type =
                (type == FrameAttachmentType::eDepth || type == FrameAttachmentType::eNormal)
                    ? TextureSamplerType::eNearestClamp
                    : TextureSamplerType::eLinearClamp;

            info = vk::DescriptorImageInfo()
                    .setSampler(vk_texture_samplers_[sampler_type].get())
                    .setImageView(vk_offscreen_images_[type][FRAME]->sampling_view())
                    .setImageLayout(vk::ImageLayout::eShaderReadOnlyOptimal);

            write = vk::WriteDescriptorSet()
                    .setDstSet(set.get())
                    .setDstBinding(static_cast<uint32_t>(type))
                    .setDstArrayElement(0)
                    .setDescriptorType(vk::DescriptorType::eCombinedImageSampler)
                    .setDescriptorCount(1)
                    .setImageInfo(pp_image_infos[static_cast<uint32_t>(type)]);
        }

        // Обновить набор
        vk_device_->logical_device().updateDescriptorSets(pp_writes, {});
        END_FOREACH
    }

    void Renderer::init_vk_rt_framebuffer_bindings()
    {
        constexpr std::array rt_attachments{
            FrameAttachmentType::eColor,
            FrameAttachmentType::eGeometry,
            FrameAttachmentType::eNormal
        };

        FOREACH_FRAME
        auto& rt_context_set = vk_raytracing_d_sets_per_frame_[FRAME];
        std::array<vk::DescriptorImageInfo, rt_attachments.size()> rt_image_infos{};
        std::array<vk::WriteDescriptorSet, rt_attachments.size()> rt_writes{};
        for (size_t i = 0; i < rt_attachments.size(); ++i)
        {
            const auto type = rt_attachments[i];
            auto& image_info = rt_image_infos[i];
            auto& write = rt_writes[i];

            image_info.setImageView(vk_offscreen_images_[type][FRAME]->render_attachment_view())
                .setImageLayout(vk::ImageLayout::eGeneral);

            write.setDstSet(rt_context_set.get())
                .setDstBinding(static_cast<uint32_t>(i + 2))
                .setDstArrayElement(0)
                .setDescriptorType(vk::DescriptorType::eStorageImage)
                .setDescriptorCount(1)
                .setImageInfo(image_info);
        }
        vk_device_->logical_device().updateDescriptorSets(rt_writes, {});
        END_FOREACH
    }

    void Renderer::init_vk_tlas_bindings()
    {
        // Связать структуры ускорения трассировки лучей верхнего уровня с вложениями дескрипторных наборов растеризации (ray query)
        FOREACH_FRAME
        auto& set = vk_rendering_d_sets_per_frame_[FRAME];
        assert(set && "Ray tracing descriptor set is not initialized");
        assert(vk_tlas_[FRAME] && "TLAS is not initialized");

        // Получаем нативный handle структуры ускорения для текущего кадра
        const vk::AccelerationStructureKHR tlas_handle = vk_tlas_[FRAME]->handle();

        // Описываем структуру расширения для дескриптора AS
        vk::WriteDescriptorSetAccelerationStructureKHR as_info{};
        as_info.setAccelerationStructures(tlas_handle);

        // Формируем запись дескриптора и подключаем as_info в pNext
        vk::WriteDescriptorSet write{};
        write.setPNext(&as_info)
             .setDstSet(set.get())
             .setDstBinding(0)
             .setDstArrayElement(0)
             .setDescriptorType(vk::DescriptorType::eAccelerationStructureKHR)
             .setDescriptorCount(1);

        // Обновляем дескрипторный набор на логическом устройстве
        auto rt_write = write;
        rt_write.setDstSet(vk_raytracing_d_sets_per_frame_[FRAME].get());

        vk_device_->logical_device().updateDescriptorSets({write, rt_write}, {});
        END_FOREACH
    }

    /**
     * @brief Инициализация TLAS (структура ускорения трассировки лучей верхнего уровня)
     * @details TLAS - структура, которая содержит информацию о всех объектах, которые нужно отрисовать, и позволяет
     * быстро находить пересечения лучей с этими объектами (своего рода набор bounding box, который позволяет быстро находить
     * пересечения лучей с объектами).
     */
    void Renderer::init_vk_tlas()
    {
        assert(vk_instance_ && "Vulkan instance is not initialized");
        assert(vk_device_ && "Vulkan device is not initialized");

        // На каждый активный кадр создаются свои независимые объекты (для параллельной работы)
        for (size_t i = 0; i < config().max_frames_in_flight; ++i)
        {
            // Буфер инстансов (Host Visible для быстрой записи CPU каждый кадр)
            vk_tlas_instance_buffers_[i] = std::make_unique<vk::utils::Buffer>(
                vk_device_.get(),
                sizeof(vk::AccelerationStructureInstanceKHR) * kMaxObjects,
                vk::BufferUsageFlagBits::eShaderDeviceAddress |
                vk::BufferUsageFlagBits::eAccelerationStructureBuildInputReadOnlyKHR,
                vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent
            );
            vk_tlas_instance_buffers_[i]->map_unsafe();


            // Предварительный расчет максимального размера TLAS под kMaxObjects
            vk::AccelerationStructureGeometryInstancesDataKHR instances_data{};
            instances_data.setArrayOfPointers(false)
                          .setData(vk_tlas_instance_buffers_[i]->device_address());

            vk::AccelerationStructureGeometryKHR geometry{};
            geometry.setGeometryType(vk::GeometryTypeKHR::eInstances)
                    .setGeometry(instances_data);

            vk::AccelerationStructureBuildGeometryInfoKHR build_info{};
            build_info.setType(vk::AccelerationStructureTypeKHR::eTopLevel)
                      .setFlags(vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastTrace)
                      .setMode(vk::BuildAccelerationStructureModeKHR::eBuild)
                      .setGeometries(geometry);

            const auto size_info = vk_device_->logical_device().getAccelerationStructureBuildSizesKHR(
                vk::AccelerationStructureBuildTypeKHR::eDevice,
                build_info,
                kMaxObjects,
                vk_loader_
            );

            // Создание самого TLAS
            vk_tlas_[i] = std::make_unique<vk::utils::AccelerationStructure>(
                vk_device_.get(),
                vk::AccelerationStructureTypeKHR::eTopLevel,
                size_info.accelerationStructureSize,
                vk_loader_
            );

            // Scratch-буфер для сборки
            vk_tlas_scratch_buffers_[i] = std::make_unique<vk::utils::Buffer>(
                vk_device_.get(),
                size_info.buildScratchSize,
                vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress,
                vk::MemoryPropertyFlagBits::eDeviceLocal
            );
        }
    }

    void Renderer::init_vk_uniforms()
    {
        assert(vk_instance_ && "Vulkan instance is not initialized");
        assert(vk_device_ && "Vulkan device is not initialized");

        // Получить необходимые объекты (пул, макеты наборов)
        const auto& ul_rasterize = vk_uniform_layouts_[ShaderProgramType::eRasterization];
        const auto& ul_screen_pass = vk_uniform_layouts_[ShaderProgramType::eScreenPass];
        const auto& ul_raytracing = vk_uniform_layouts_[ShaderProgramType::eRaytracing];

        assert(ul_rasterize && "Rasterization uniform layout is not initialized");
        assert(ul_screen_pass && "Post-processing uniform layout is not initialized");
        assert(ul_raytracing && "Raytracing uniform layout is not initialized");

        // Выделить дескрипторный набор для камеры (для растеризации и пост-обработки)
        vk_rendering_d_sets_[UniformRasterDSetType::eViewUBO] =
            std::move(ul_rasterize->allocate_sets(static_cast<size_t>(UniformRasterDSetType::eViewUBO), 1).front());
        vk_screen_d_sets_[UniformScreenDSetType::eViewUBO] =
            std::move(ul_screen_pass->allocate_sets(static_cast<size_t>(UniformScreenDSetType::eViewUBO), 1).front());
        vk_raytracing_d_sets_[UniformRaytracingDSetType::eViewUBO] =
            std::move(ul_raytracing->allocate_sets(static_cast<size_t>(UniformRaytracingDSetType::eViewUBO), 1).front());
        // Выделить дескрипторный набор для uniform-буферов настроен экранных эффектов
        vk_screen_d_sets_[UniformScreenDSetType::eScreenPassUBOs] =
            std::move(ul_screen_pass->allocate_sets(static_cast<size_t>(UniformScreenDSetType::eScreenPassUBOs), 1).front());
        // Выделить дескрипторный набор для uniform-буферов объектов (трансформации)
        vk_rendering_d_sets_[UniformRasterDSetType::eObjectUBOs] =
            std::move(ul_rasterize->allocate_sets(static_cast<size_t>(UniformRasterDSetType::eObjectUBOs), 1).front());
        vk_raytracing_d_sets_[UniformRaytracingDSetType::eObjectUBOs] =
            std::move(ul_raytracing->allocate_sets(static_cast<size_t>(UniformRaytracingDSetType::eObjectUBOs), 1).front());
        // Выделить дескрипторный набор для uniform-буферов материалов (блики, шероховатость и прочее)
        vk_rendering_d_sets_[UniformRasterDSetType::eMaterialUBOs] =
            std::move(ul_rasterize->allocate_sets(static_cast<size_t>(UniformRasterDSetType::eMaterialUBOs), 1).front());
        // Выделить дескрипторный набор для текстур материалов (по массиву дескрипторов на каждый вид текстур)
        vk_rendering_d_sets_[UniformRasterDSetType::eMaterialTextures] =
            std::move(ul_rasterize->allocate_sets(static_cast<size_t>(UniformRasterDSetType::eMaterialTextures), 1).front());
        // Выделить дескрипторный набор для источников света
        vk_rendering_d_sets_[UniformRasterDSetType::eLightUBOs] =
            std::move(ul_rasterize->allocate_sets(static_cast<size_t>(UniformRasterDSetType::eLightUBOs), 1).front());
        // Выделить наборы трассировки для параметров материалов, текстур и источников света
        vk_raytracing_d_sets_[UniformRaytracingDSetType::eMaterialUBOs] =
            std::move(ul_raytracing->allocate_sets(static_cast<size_t>(UniformRaytracingDSetType::eMaterialUBOs), 1).front());
        vk_raytracing_d_sets_[UniformRaytracingDSetType::eMaterialTextures] =
            std::move(ul_raytracing->allocate_sets(static_cast<size_t>(UniformRaytracingDSetType::eMaterialTextures), 1).front());
        vk_raytracing_d_sets_[UniformRaytracingDSetType::eLightUBOs] =
            std::move(ul_raytracing->allocate_sets(static_cast<size_t>(UniformRaytracingDSetType::eLightUBOs), 1).front());

        // Выделить дескрипторные наборы пост-процессинга (текстуры кадровых буферов)
        auto pp_sets = ul_screen_pass->allocate_sets(static_cast<size_t>(UniformScreenDSetType::eFrameTextures), config().max_frames_in_flight);
        FOREACH_FRAME
        vk_screen_d_sets_per_frame_[FRAME] = std::move(pp_sets[FRAME]);
        END_FOREACH

        // Выделить дескрипторные наборы трассировки лучей (TLAS) для стадии растеризации
        auto raster_tlas_sets = ul_rasterize->allocate_sets(static_cast<size_t>(UniformRasterDSetType::eRayTracingTLAS), config().max_frames_in_flight);
        // Выделить дескрипторные наборы трассировки лучей (TLAS, буферы вывода) для стадии трассировки лучей
        auto rt_context_sets = ul_raytracing->allocate_sets(static_cast<size_t>(UniformRaytracingDSetType::eRayTracingContext), config().max_frames_in_flight);
        FOREACH_FRAME
        vk_rendering_d_sets_per_frame_[FRAME] = std::move(raster_tlas_sets[FRAME]);
        vk_raytracing_d_sets_per_frame_[FRAME] = std::move(rt_context_sets[FRAME]);
        END_FOREACH

        // Uniform буферы
        {
            // Выравнивание для uniform буферов
            const auto ubo_alignment = vk_device_->physical_device()
                .getProperties()
                .limits
                .minUniformBufferOffsetAlignment;

            // Выравнивание для storage буферов
            const auto sbo_alignment = vk_device_->physical_device()
                .getProperties()
                .limits
                .minStorageBufferOffsetAlignment;

            // Выделить uniform буфер для камеры (вид, проекция)
            vk_uniform_buffers_[UniformBufferType::eView] = std::make_unique<vk::utils::Buffer>(
                vk_device_.get(),
                size_align(sizeof(uniforms::Camera), ubo_alignment) * kMaxCameras,
                vk::BufferUsageFlagBits::eUniformBuffer,
                vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);

            // Выделить uniform буфер для трансформаций объектов сцены
            vk_uniform_buffers_[UniformBufferType::eObjects] = std::make_unique<vk::utils::Buffer>(
                vk_device_.get(),
                size_align(sizeof(uniforms::Object), sbo_alignment) * kMaxObjects,
                vk::BufferUsageFlagBits::eStorageBuffer,
                vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);

            // Выделить uniform буфер для параметров материала (Blin-Phong)
            vk_uniform_buffers_[UniformBufferType::eMaterials] = std::make_unique<vk::utils::Buffer>(
                vk_device_.get(),
                size_align(sizeof(biggest_of_t<uniforms::Material>), sbo_alignment) * kMaxMaterials,
                vk::BufferUsageFlagBits::eStorageBuffer,
                vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);

            // Выделить uniform буфер для источников света
            vk_uniform_buffers_[UniformBufferType::eLightSources] = std::make_unique<vk::utils::Buffer>(
                vk_device_.get(),
                size_align(sizeof(uniforms::LightSettings), sbo_alignment) * kMaxObjects,
                vk::BufferUsageFlagBits::eStorageBuffer,
                vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);

            // Выделить uniform буфер для индексов источников
            vk_uniform_buffers_[UniformBufferType::eLightSourcesActive] = std::make_unique<vk::utils::Buffer>(
                vk_device_.get(),
                size_align(sizeof(uniforms::LightIndices), sbo_alignment),
                vk::BufferUsageFlagBits::eStorageBuffer,
                vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);

            // Выделить uniform буфер для настроек экранных эффектов
            vk_uniform_buffers_[UniformBufferType::eScreenPasses] = std::make_unique<vk::utils::Buffer>(
                vk_device_.get(),
                size_align(sizeof(biggest_of_t<uniforms::ScreenPass>), sbo_alignment) * kMaxScreenPasses,
                vk::BufferUsageFlagBits::eStorageBuffer,
                vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);

            // Выделить uniform буфер для описания геометрии объектов сцены (трассировка лучей)
            vk_uniform_buffers_[UniformBufferType::eRTSceneData] = std::make_unique<vk::utils::Buffer>(
                vk_device_.get(),
                sizeof(uniforms::MeshGeometryInfo) * kMaxObjects,
                vk::BufferUsageFlagBits::eStorageBuffer,
                vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent);
        }

        // Связать дескрипторы и буферы
        std::vector<vk::WriteDescriptorSet> writes;
        std::vector<vk::DescriptorBufferInfo> buffer_infos;

        // Зарезервировать память контейнеров перед использованием (важно из-за особенностей API!)
        buffer_infos.reserve(20);
        writes.reserve(20 + config().max_frames_in_flight);

        // Камера (set = UniformRasterDSetType::eViewUBO|UniformScreenDSetType::eViewUBO, binding = 0)
        {
            buffer_infos.emplace_back(vk::DescriptorBufferInfo()
                .setBuffer(vk_uniform_buffers_[UniformBufferType::eView]->vk_buffer())
                .setOffset(0)
                .setRange(sizeof(uniforms::Camera)));

            writes.emplace_back(vk::WriteDescriptorSet()
                .setDstSet(vk_rendering_d_sets_[UniformRasterDSetType::eViewUBO].get())
                .setDstBinding(0)
                .setDstArrayElement(0)
                .setDescriptorType(vk::DescriptorType::eUniformBuffer)
                .setDescriptorCount(1)
                .setPBufferInfo(&buffer_infos.back()));

            writes.emplace_back(vk::WriteDescriptorSet()
                .setDstSet(vk_screen_d_sets_[UniformScreenDSetType::eViewUBO].get())
                .setDstBinding(0)
                .setDstArrayElement(0)
                .setDescriptorType(vk::DescriptorType::eUniformBuffer)
                .setDescriptorCount(1)
                .setPBufferInfo(&buffer_infos.back()));

            writes.emplace_back(vk::WriteDescriptorSet()
                .setDstSet(vk_raytracing_d_sets_[UniformRaytracingDSetType::eViewUBO].get())
                .setDstBinding(0)
                .setDstArrayElement(0)
                .setDescriptorType(vk::DescriptorType::eUniformBuffer)
                .setDescriptorCount(1)
                .setPBufferInfo(&buffer_infos.back()));
        }

        // Трансформации объектов (set = UniformRasterDSetType::eObjectUBOs, binding = 0)
        {
            buffer_infos.emplace_back(vk::DescriptorBufferInfo()
                .setBuffer(vk_uniform_buffers_[UniformBufferType::eObjects]->vk_buffer())
                .setOffset(0)
                .setRange(sizeof(uniforms::Object) * kMaxObjects));

            writes.emplace_back(vk::WriteDescriptorSet()
                .setDstSet(vk_rendering_d_sets_[UniformRasterDSetType::eObjectUBOs].get())
                .setDstBinding(0)
                .setDstArrayElement(0)
                .setDescriptorType(vk::DescriptorType::eStorageBuffer)
                .setDescriptorCount(1)
                .setPBufferInfo(&buffer_infos.back()));

            writes.emplace_back(vk::WriteDescriptorSet()
                .setDstSet(vk_raytracing_d_sets_[UniformRaytracingDSetType::eObjectUBOs].get())
                .setDstBinding(0)
                .setDstArrayElement(0)
                .setDescriptorType(vk::DescriptorType::eStorageBuffer)
                .setDescriptorCount(1)
                .setPBufferInfo(&buffer_infos.back()));
        }

        // Параметры материалов (set = UniformRasterDSetType::eMaterialUBOs, binding = 0)
        {
            buffer_infos.emplace_back(vk::DescriptorBufferInfo()
                .setBuffer(vk_uniform_buffers_[UniformBufferType::eMaterials]->vk_buffer())
                .setOffset(0)
                .setRange(vk_uniform_buffers_[UniformBufferType::eMaterials]->size()));

            writes.emplace_back(vk::WriteDescriptorSet()
                .setDstSet(vk_rendering_d_sets_[UniformRasterDSetType::eMaterialUBOs].get())
                .setDstBinding(0)
                .setDstArrayElement(0)
                .setDescriptorType(vk::DescriptorType::eStorageBuffer)
                .setDescriptorCount(1)
                .setPBufferInfo(&buffer_infos.back()));

            writes.emplace_back(vk::WriteDescriptorSet()
                .setDstSet(vk_raytracing_d_sets_[UniformRaytracingDSetType::eMaterialUBOs].get())
                .setDstBinding(0)
                .setDstArrayElement(0)
                .setDescriptorType(vk::DescriptorType::eStorageBuffer)
                .setDescriptorCount(1)
                .setPBufferInfo(&buffer_infos.back()));
        }

        // Параметры экранных проходов (set = UniformScreenDSetType::eScreenPassUBOs, binding = 0)
        {
            buffer_infos.emplace_back(vk::DescriptorBufferInfo()
                .setBuffer(vk_uniform_buffers_[UniformBufferType::eScreenPasses]->vk_buffer())
                .setOffset(0)
                .setRange(sizeof(biggest_of_t<uniforms::ScreenPass>) * kMaxScreenPasses));

            writes.emplace_back(vk::WriteDescriptorSet()
                .setDstSet(vk_screen_d_sets_[UniformScreenDSetType::eScreenPassUBOs].get())
                .setDstBinding(0)
                .setDstArrayElement(0)
                .setDescriptorType(vk::DescriptorType::eStorageBuffer)
                .setDescriptorCount(1)
                .setPBufferInfo(&buffer_infos.back()));
        }

        // Источники света (set = UniformRasterDSetType::eLightUBOs, binding = 0)
        {
            buffer_infos.emplace_back(vk::DescriptorBufferInfo()
                .setBuffer(vk_uniform_buffers_[UniformBufferType::eLightSources]->vk_buffer())
                .setOffset(0)
                .setRange(vk_uniform_buffers_[UniformBufferType::eLightSources]->size()));

            writes.emplace_back(vk::WriteDescriptorSet()
                .setDstSet(vk_rendering_d_sets_[UniformRasterDSetType::eLightUBOs].get())
                .setDstBinding(0)
                .setDstArrayElement(0)
                .setDescriptorType(vk::DescriptorType::eStorageBuffer)
                .setDescriptorCount(1)
                .setPBufferInfo(&buffer_infos.back()));

            writes.emplace_back(vk::WriteDescriptorSet()
                .setDstSet(vk_raytracing_d_sets_[UniformRaytracingDSetType::eLightUBOs].get())
                .setDstBinding(0)
                .setDstArrayElement(0)
                .setDescriptorType(vk::DescriptorType::eStorageBuffer)
                .setDescriptorCount(1)
                .setPBufferInfo(&buffer_infos.back()));
        }

        // Индексы активных источников света (set = UniformRasterDSetType::eLightUBOs, binding = 1)
        {
            buffer_infos.emplace_back(vk::DescriptorBufferInfo()
                .setBuffer(vk_uniform_buffers_[UniformBufferType::eLightSourcesActive]->vk_buffer())
                .setOffset(0)
                .setRange(sizeof(uniforms::LightIndices)));

            writes.emplace_back(vk::WriteDescriptorSet()
                .setDstSet(vk_rendering_d_sets_[UniformRasterDSetType::eLightUBOs].get())
                .setDstBinding(1)
                .setDstArrayElement(0)
                .setDescriptorType(vk::DescriptorType::eStorageBuffer)
                .setDescriptorCount(1)
                .setPBufferInfo(&buffer_infos.back()));

            writes.emplace_back(vk::WriteDescriptorSet()
                .setDstSet(vk_raytracing_d_sets_[UniformRaytracingDSetType::eLightUBOs].get())
                .setDstBinding(1)
                .setDstArrayElement(0)
                .setDescriptorType(vk::DescriptorType::eStorageBuffer)
                .setDescriptorCount(1)
                .setPBufferInfo(&buffer_infos.back()));
        }

        // Описание геометрии объектов для трассировки лучей (set = UniformRaytracingDSetType::eRayTracingContext, binding = 1)
        {
            buffer_infos.emplace_back(vk::DescriptorBufferInfo()
                .setBuffer(vk_uniform_buffers_[UniformBufferType::eRTSceneData]->vk_buffer())
                .setOffset(0)
                .setRange(sizeof(uniforms::MeshGeometryInfo) * kMaxObjects));

            FOREACH_FRAME
            writes.emplace_back(vk::WriteDescriptorSet()
                .setDstSet(vk_raytracing_d_sets_per_frame_[FRAME].get())
                .setDstBinding(1)
                .setDstArrayElement(0)
                .setDescriptorType(vk::DescriptorType::eStorageBuffer)
                .setDescriptorCount(1)
                .setPBufferInfo(&buffer_infos.back()));
            END_FOREACH
        }

        // Связать дескрипторы с буферами
        vk_device_->logical_device().updateDescriptorSets(writes, {});

        // Подготовить uniform буферы к записи (разметка памяти)
        vk_uniform_buffers_[UniformBufferType::eView]->map_unsafe();
        vk_uniform_buffers_[UniformBufferType::eObjects]->map_unsafe();
        vk_uniform_buffers_[UniformBufferType::eMaterials]->map_unsafe();
        vk_uniform_buffers_[UniformBufferType::eScreenPasses]->map_unsafe();
        vk_uniform_buffers_[UniformBufferType::eLightSources]->map_unsafe();
        vk_uniform_buffers_[UniformBufferType::eLightSourcesActive]->map_unsafe();
        vk_uniform_buffers_[UniformBufferType::eRTSceneData]->map_unsafe();
    }

    /**
     * @brief Инициализирует командные буферы рендеринга.
     * @details Выделяет столько первичных командных буферов, сколько допустимо активных кадров
     * (config_.max_frames_in_flight). Это позволяет каждому кадру иметь свой буфер команд и
     * рендериться независимо от других, не блокируя выполнение при ожидании синхронизации
     * предыдущих кадров. Буферы выделяются из командного пула графической группы
     * (eGraphicsAndPresent).
     */
    void Renderer::init_vk_command_buffers()
    {
        assert(vk_instance_ && "Vulkan instance is not initialized");
        assert(vk_device_ && "Vulkan device is not initialized");

        // Получить нужный командный пул у устройства
        constexpr auto g_idx = static_cast<size_t>(CmdGroupType::eGraphicsAndPresent);
        const auto& pool = vk_device_->queue_group(g_idx).command_pools.front();

        // Выделяем столько командных буферов, сколько предполагается активных кадров
        vk_command_buffers_ = vk_device_->logical_device().allocateCommandBuffersUnique(
            vk::CommandBufferAllocateInfo()
            .setCommandPool(pool.get())
            .setLevel(vk::CommandBufferLevel::ePrimary)
            .setCommandBufferCount(config().max_frames_in_flight));
    }

    /**
     * @brief Инициализирует примитивы синхронизации рендеринга.
     * @details Создаёт наборы семафоров и заборов (fence) для каждого активного (in‑flight) кадра —
     * ровно config_.max_frames_in_flight штук. Это позволяет кадрам выполняться независимо: пока GPU
     * обрабатывает один кадр, CPU может записывать команды для следующего, не блокируясь на ожиданиях.
     */
    void Renderer::init_vk_synchronization()
    {
        assert(vk_instance_ && "Vulkan instance is not initialized");
        assert(vk_device_ && "Vulkan device is not initialized");

        const auto& ld = vk_device_->logical_device();

        // Резервируем место под максимальное количество кадров в полете
        const auto max_frames = static_cast<size_t>(config().max_frames_in_flight);
        const auto sp_images = static_cast<size_t>(config().swap_chain_images);

        vk_render_available_semaphore_.reserve(max_frames);
        vk_frame_fence_.reserve(max_frames);

        for (size_t i = 0; i < max_frames; ++i)
        {
            // Семафор: "Картинка получена из SwapChain и готова к рендерингу" (на каждый frame in flight)
            vk_render_available_semaphore_.emplace_back(ld.createSemaphoreUnique(vk::SemaphoreCreateInfo{}));
            // Фенс: "GPU полностью закончил выполнять этот кадр, CPU может собирать ресурсы"
            // Важно: создаем изначально в сигнальном состоянии, чтобы waitForFences не завис на самом первом кадре.
            vk_frame_fence_.emplace_back(ld.createFenceUnique(vk::FenceCreateInfo{vk::FenceCreateFlagBits::eSignaled}));
        }

        // Семафор завершения рендеринга создается под каждое изображение SwapChain (индексируется по available_sc_image_)
        vk_render_finished_semaphore_.clear();
        vk_render_finished_semaphore_.reserve(sp_images);
        for (size_t i = 0; i < sp_images; ++i)
        {
            // Семафор: "Рендеринг в командном буфере завершен, можно передавать на экран"
            vk_render_finished_semaphore_.emplace_back(ld.createSemaphoreUnique(vk::SemaphoreCreateInfo{}));
        }
    }

    /**
     * @brief Обновляет (пересоздаёт) объекты, зависящие от поверхности.
     * @details Вызывается при изменении размеров/параметров поверхности (resize, смена DPI, alt‑tab и т.п.).
     * Выполняет полную реконфигурацию: ждём завершения GPU (waitIdle), временно отключаем рендеринг и сбрасываем
     * индекс кадра; очищаем командные буферы и уничтожаем кадровые буферы; пересоздаём swap‑chain (с учётом oldSwapchain),
     * затем создаём новые framebuffer’ы под его изображения и заново выделяем командные буферы для актуальных кадровых
     * буферов. Командные буферы выделяются заново, так как старые могли содержать команды, ссылающиеся на объекты
     * старого swap‑chain (изображения, размеры, макеты), что недопустимо. В конце рендеринг снова включается.
     */
    void Renderer::refresh_vk_surface()
    {
        assert(vk_instance_ && "Vulkan instance is not initialized");
        assert(vk_surface_ && "Vulkan surface is not initialized");
        assert(vk_device_ && "Vulkan device is not initialized");

        // Ожидать завершения всех команд
        cmd_wait_for_all();

        // Отключить рендеринг и сбросить кадр
        is_active_ = false;
        frame_count_ = 0;
        frame_index_ = 0;

        // Очистить командные буферы
        vk_command_buffers_.clear();
        log_info("Vulkan: command buffers cleared.");

        // Уничтожить кадровые буферы
        vk_swap_chain_images_ = {};
        vk_offscreen_images_ = {};
        log_info("Vulkan: Framebuffers cleared.");

        // Пере-создать swap-chain (старый будет задействован при создании нового, затем удален)
        init_vk_swap_chain();
        log_info("Vulkan: swap-chain recreated.");

        // Создать новые кадровые буферы
        init_vk_framebuffers();
        const auto extent_render = vk_offscreen_images_[FrameAttachmentType::eCompositing].front()->extent();
        const auto extent_swap_chain = vk_swap_chain_images_.front()->extent();
        const std::string extent_render_str = std::to_string(extent_render.width) + "x" + std::to_string(extent_render.height);
        const std::string extent_swap_chain_str = std::to_string(extent_swap_chain.width) + "x" + std::to_string(extent_swap_chain.height);
        log_info("Vulkan: Framebuffers initialized (" + extent_render_str + " -> " + extent_swap_chain_str + ").");

        // Создать новые командные буферы
        init_vk_command_buffers();
        log_info("Vulkan: command buffers recreated.");

        // Пересоздать семафоры презентации для нового swap-chain
        vk_render_finished_semaphore_.clear();
        for (uint32_t i = 0; i < config().swap_chain_images; ++i){
            vk_render_finished_semaphore_.emplace_back(vk_device_->logical_device().createSemaphoreUnique(vk::SemaphoreCreateInfo{}));
        }

        // Связать кадровые (offscreen) буферы с дескрипторами экранных и RT-проходов
        init_vk_screen_framebuffer_bindings();
        init_vk_rt_framebuffer_bindings();

        // Включить рендеринг
        is_active_ = true;
    }
}
