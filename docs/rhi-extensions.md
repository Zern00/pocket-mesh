# Возможности RHI на Android

Срез от 31 декабря 2026 года для [архитектуры RHI](rhi.md).
Ниже перечислены требования для запуска, ориентиры для проектирования и
предложения, которые ещё предстоит обсудить.

## Требования к бэкендам

- Основной путь использует Vulkan 1.1, классические render pass, framebuffer,
  графические и вычислительные пайплайны, `vkCmdPipelineBarrier` и `vkQueueSubmit`.
  Версия в DeviceInfo показывает целевой API. Она не описывает максимум драйвера.
  GLSL 450 компилируется и проверяется для Vulkan 1.1. Для GLES генерируется GLSL ES.
- `Auto` пробует Vulkan, затем GLES 3.0. Явный выбор исключает тихую замену API.
  Создание Device и создание экранной поверхности могут завершиться по-разному.
  В Preview обрабатывается и отказ при создании swapchain.
- Для Android нужны surface, android_surface и swapchain. Текущая реализация
  [вывода](../renderer/src/rhi/vulkan/screen.inl) копирует цвет в изображение
  swapchain. Проверяем очередь present, формат с подходящим цветовым пространством
  и `VK_IMAGE_USAGE_TRANSFER_DST_BIT` для конкретной поверхности.
- Отдельная сборка `-DPOCKETSCENE_TEST_SHADER_OBJECTS=ON` требует реальных
  `VK_EXT_shader_object`, `VK_KHR_dynamic_rendering`, `VK_KHR_create_renderpass2`
  и `VK_KHR_depth_stencil_resolve` с необходимыми feature bits.
  [VUID-08876](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdDraw.html#VUID-vkCmdDraw-None-08876)
  требует Dynamic Rendering для графических Shader Objects. В обеих сборках
  синхронизация классическая. Дальнейшая судьба Shader Objects открыта.
- На хосте штатная сборка и сборка с Tracy прошли по 20 тестов, включая
  проверку без обеих опциональных оптимизаций пайплайнов. В сборке Shader
  Objects прошли шесть Vulkan-тестов. На Android Emulator API 37 с Lavapipe
  Preview показал HDR-кадр 1080×1618 через Vulkan 1.1 при первом и повторном
  запуске. В файле оказалось 16 байт заголовка приложения и 32 байта заголовка
  Vulkan. Выигрыш от кеша нужно измерить отдельно на физических телефонах.

### Внутренние требования Vulkan 1.1

Обязательны `VK_KHR_image_format_list`, `VK_KHR_imageless_framebuffer`,
`VK_EXT_pipeline_creation_cache_control`, `VK_EXT_pipeline_creation_feedback`
и биты imagelessFramebuffer и pipelineCreationCacheControl. Проверяем при выборе
адаптера. При отказе Auto пробует GLES. Публичный Extension не содержит этих флагов.

Опциональные пути — `VK_EXT_extended_dynamic_state` с extendedDynamicState и
`VK_EXT_graphics_pipeline_library` с `VK_KHR_pipeline_library` и graphicsPipelineLibrary.
Для быстрой линковки проверяем graphicsPipelineLibraryFastLinking. При отсутствии
поддержки остаются статические состояния и монолитные пайплайны. Extended Dynamic
State 2/3, Pipeline Binary и асинхронная компиляция отложены.

По [таблицам GPUInfo](https://github.com/SaschaWillems/vulkan.gpuinfo.org/blob/master/docs/api.md)
из 1 203 названий телефонов 905 имеют запись feedback, 868 — cache control,
630 — extended dynamic state, 187 — graphics pipeline library. У 821 совпадают
драйвер и дата первых двух записей. Из них 701 имеет обе записи для imageless,
590 — совпадение всех четырёх по драйверу и дате. Это оценка по выборке,
не гарантия совместимости и не доля рынка.

## AVP 2022 как ориентир для renderer

Для проектирования материалов, проходов и ассетов ориентируемся на
[AVP 2022, revision 3](https://github.com/KhronosGroup/Vulkan-Profiles/blob/main/profiles/Android/VP_ANDROID_vulkan_profile_2022.json).
Профиль задаёт API 1.1.106 и ряд дополнительных требований. Мы не проверяем
полное соответствие профилю при запуске. Обязательные расширения PocketScene проверяются отдельно от AVP. Для GLES действуют его собственные лимиты.

По [статистике Google за октябрь 2025 года](https://developer.android.com/ndk/guides/graphics/android-vulkan-profile)
среди активных устройств с Vulkan доля AVP 2021 составляла 95,5%, AVP 2022 — 86,5%,
AVP 2025 — 80,1%. Эти доли не измеряют совместимость с PocketScene.
[AVP 2025](https://github.com/KhronosGroup/Vulkan-Profiles/blob/main/profiles/Android/VP_ANDROID_vulkan_profile_2025.json)
остаётся источником кандидатов для оптимизации. Оба профиля обходятся без
Shader Objects, Dynamic Rendering, Synchronization2 и Fragment Density Map.

| Параметр | Минимум AVP 2022 | Следствие для проекта |
| --- | --- | --- |
| 2D, cube, 3D, слои массива | 4096, 4096, 512, 256 | Проверять реальные размеры через DeviceLimits |
| Цветовые вложения | 4 | Для G-buffer сейчас достаточно двух |
| Descriptor sets | 4 | Возможная схема для будущих материалов — Frame, Scene, Material, Object. В Preview сейчас две группы для сцены и отдельная раскладка post |
| Push constants | 128 байт | [Object в Preview](../renderer/src/scene/preview.cpp) занимает все 128. При росте данных рассмотреть UBO или SSBO с индексом в push constants |
| UBO и SSBO | 16 КиБ и 128 МиБ на диапазон | Учитывать выравнивания устройства. Это не бюджет доступной памяти |
| На одну стадию | 16 sampled images, 16 samplers, 12 UBO, 4 SSBO, 4 storage images | Учитывать также суммарные ограничения раскладки |
| Compute | 128 вызовов в группе, 16 КиБ общей памяти | Максимумы по осям 128 × 128 × 64, произведение ограничено отдельно |
| MSAA | 1× и 4× для базовых классов framebuffer | Проверять формат и usage. Для sampled integer images гарантирован только 1× |

Профиль предусматривает ASTC LDR, ETC2, independent blend, sample rate shading,
shaderInt16, multiview, fragment stores and atomics, динамическую индексацию
ряда массивов дескрипторов, RenderPass 2, Android Hardware Buffer, driver properties,
incremental present и display timing. Часть из них RHI не включает и не предоставляет.
Индексация массивов в профиле не гарантирует полноценный bindless.
В базу также не закладываем FP16-арифметику, timeline semaphores, buffer device
address, анизотропию, wireframe, multi draw indirect, memory budget и swapchain maintenance.

### Форматы и качество

| Назначение | Текущий выбор или предложение | Что проверить |
| --- | --- | --- |
| Нормали и идентификатор | Сейчас RGBA8 UNORM и R32 UINT. Для нормалей можно испытать RG16 FLOAT с октаэдрическим кодированием | Для ID сохранять точность, nearest и отключённое смешивание |
| Reverse Z | D32 FLOAT при поддержке, запасной D16 UNORM | Профиль не гарантирует D32 как depth attachment. Для D16 проверить точность на больших сценах |
| Forward | RGBA16 FLOAT, при невозможности RGBA8 UNORM | Sampled, attachment, blend и успешное выделение памяти. Внутренний HDR не означает HDR-вывод на дисплей |
| Текстуры | Кандидаты — ASTC 6×6 для цвета, 4×4 для нормалей, ETC2 для совместимости | Проверить конкретный формат и цветовое пространство. Сжатые sRGB-варианты отдельно сверить с публичным Format |
| Будущие эффекты | R8 UNORM для SSAO, RGBA16 FLOAT для bloom | Сначала оценить память и время GPU |

## Как читать SupportsExtension

Целевой контракт — `true` означает, что созданный Device предоставляет реализацию
операции. Бэкенд сопоставляет один флаг с core API, расширениями, feature bits,
очередью и доступными функциями. `SupportsExtensions` проверяет все переданные
значения. Для изображения дополнительно вызываем `GetFormatProperties` и
`SupportsImage(desc)`. Выделение памяти всё ещё может завершиться ошибкой.

Сверено с [перечислением](../renderer/include/pocketscene/rhi/types.hpp),
[инициализацией Vulkan](../renderer/src/rhi/vulkan/context.cpp) и таблицами
[Vulkan](../renderer/src/rhi/vulkan/capabilities.cpp) и [GLES](../renderer/src/rhi/gles3/capabilities.cpp).

| Флаг RHI | Vulkan | GLES | Ограничение |
| --- | --- | --- | --- |
| ShaderObject, DynamicRendering | Только тестовая сборка | Нет | Способ исполнения внутри бэкенда |
| ComputeShader | Compute на выбранной очереди | Путь ES 3.1+ | Проверять размер группы |
| StorageBuffer, StorageImage | Базовые возможности | Путь ES 3.1+ | Проверять диапазон, стадию, usage и формат |
| NonSolidFill | По fillModeNonSolid | Нет | Проверяется при задании состояния |
| SamplerAnisotropy | По feature | EXT_texture_filter_anisotropic | Учитывать maxSamplerAnisotropy |
| TextureView | Да | При наличии функции texture view | Ограничивает независимые поддиапазоны, базовый ImageView доступен отдельно |
| TextureCompressionETC2, TextureCompressionASTC | По включённым features | ETC2 в ES 3.0, ASTC по версии или расширению | Проверять конкретный Format |
| MemoryBudget | EXT_memory_budget через VMA | Нет | Пустой budgetBytes означает отсутствие оценки |
| DebugUtils | При успешной настройке | При успешной настройке | Debug и validation выбираются при создании |
| TimestampQueries | timestampValidBits очереди | EXT_disjoint_timer_query | Это возможность измерения. Сбор Tracy требует отдельной конфигурации |
| SwapchainMaintenance | KHR либо EXT при наличии зависимостей, feature и команды release | Нет | Обычный вывод работает и без maintenance |

## Охват расширений на телефонах

Срез [Vulkan Hardware Database](https://github.com/SaschaWillems/vulkan.gpuinfo.org/blob/master/docs/api.md)
от 31 декабря 2026 года. Данные Sascha Willems, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
Списки первых известных драйверов сопоставлены с [каталогом Google Play](https://storage.googleapis.com/play_public/supported_devices.csv).
Отобраны телефонные линейки 17 брендов с записью swapchain. Сгруппированы 1 760
вариантов по 1 203 торговым названиям внутри бренда. Код модели сопоставлялся
без учёта регистра, POCO F1 сопоставлен по названию. Достаточно одного варианта
с подтверждением. Отсутствие записи не доказывает отсутствие функции.
Региональные модификации, прошивки и сторонние драйверы могут различаться.
Это выборка моделей, доли продаж и активных установок неизвестны.

| Запрос GPUInfo для Android | Торговых названий | После сверки для Vulkan 1.1+ |
| --- | ---: | ---: |
| [VK_EXT_shader_object](https://vulkan.gpuinfo.org/api/v2/drivercoverage/extension?extension=VK_EXT_shader_object&platform=android) | 2 | См. ниже |
| [shaderObject](https://vulkan.gpuinfo.org/api/v2/drivercoverage/feature2?extension=VK_EXT_shader_object&feature=shaderObject&platform=android) | 1 | Штатный драйвер не подтверждён |
| [VK_EXT_fragment_density_map](https://vulkan.gpuinfo.org/api/v2/drivercoverage/extension?extension=VK_EXT_fragment_density_map&platform=android) | 781 | Решение принимаем по feature |
| [fragmentDensityMap](https://vulkan.gpuinfo.org/api/v2/drivercoverage/feature2?extension=VK_EXT_fragment_density_map&feature=fragmentDensityMap&platform=android) | 779 | 770 (64,0%) |
| [fragmentDensityMapDynamic](https://vulkan.gpuinfo.org/api/v2/drivercoverage/feature2?extension=VK_EXT_fragment_density_map&feature=fragmentDensityMapDynamic&platform=android) | 419 | 397 (33,0%) |
| [fragmentDensityMapNonSubsampledImages](https://vulkan.gpuinfo.org/api/v2/drivercoverage/feature2?extension=VK_EXT_fragment_density_map&feature=fragmentDensityMapNonSubsampledImages&platform=android) | 395 | 385 (32,0%) |

Для Galaxy S24+ SM-S926B запись shaderObject относится к AMD 26.2.99, тогда как
записи dynamicRendering и synchronization2 относятся к Samsung 2.0.0.
У POCO F1 известно расширение без подтверждения feature. По этим данным нельзя
обещать работу Shader Objects на заводской прошивке. В Android Emulator 37.1.11
на одном образе API 37 x86_64 расширение не объявлено ни в одном из шести режимов GPU.

Для FDM оставляли базовую функцию с API от 1.1 и тем же vendor ID, что у swapchain.
Для дополнительных функций требовали совпадения vendor ID, device ID, версии API,
драйвера и даты с базовой функцией. Разные даты первых отчётов могут занижать
результат. В этой выборке обычные вложения подтверждались преимущественно на
Qualcomm, динамические карты на ARM. Не выбираем путь по названию GPU.

## Fragment Density Map остаётся экспериментом

[VK_EXT_fragment_density_map](https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_fragment_density_map.html)
совместим с классическими render pass. Плотность задаёт подсказку GPU по областям
кадра. Она может уменьшить работу фрагментного шейдера. Количество draw calls
и объём обработки вершин сохраняются.

Предлагаемый первый эксперимент после появления измеримой нагрузки на fragment shader:

1. Сравнить обычный рендеринг, снижение разрешения и фиксированную карту при
   вращении камеры. На остановке возвращать полное качество. Сохранить
   полноразмерные UI и выбор объекта. Вариант с фокусом на объекте оценить отдельно.
2. Сначала требовать базовую функцию и `fragmentDensityMapNonSubsampledImages`.
   Динамический флаг регулирует момент обновления карты и не требуется для
   заранее подготовленной карты. Без поддержки обычных вложений нужны специальные
   изображения и сэмплеры. Этот путь пока отложен.
3. Проверить Forward с читаемой глубиной из G-buffer и сравнением Equal.
   Сравнить края, тонкую геометрию, альфа-тест, нормали и ID с эталоном.
   Не включать FDM для прохода ID без проверки точности выбора.
4. На физических устройствах измерить время GPU по проходам и всего кадра,
   задержки p95 и нагрев при одинаковых сценах и разрешениях. Оценить затраты
   на карту и дополнительные проходы. Решение принимать по измерениям.

Если эксперимент оправдается, обсудить три логических флага FDM, опциональный
ImageView в RenderingInfo, формат карты и пределы texel, usage, layout, стадии,
доступы и ключ совместимости render pass. Сейчас этих элементов в RHI нет.
[Пример Khronos](https://docs.vulkan.org/samples/latest/samples/extensions/fragment_density_map/README.html).

## Границы публичного API

DrawIndirect, MultiDrawIndirect, IndependentBlend и PresentScaling исключены
до появления соответствующих операций. Внутренние оптимизации выбирает Vulkan.
Приложение видит только реализованные возможности и результат экспорта кеша.
