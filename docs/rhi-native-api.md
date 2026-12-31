# PocketScene RHI — соответствия OpenGL ES и Vulkan

Справочник к [архитектуре RHI](rhi.md). Таблицы связывают публичные операции
с вызовами драйверов. В последнем разделе приведены команды сборки и проверки.

## Устройство и ресурсы

| RHI | OpenGL ES | Vulkan |
| --- | --- | --- |
| Device | EGL display, config, context, pbuffer 1×1, `eglMakeCurrent` | Instance, physical device, логическое устройство и graphics queue |
| DeviceDesc::pipelineCacheData и GetPipelineCacheData | Вход игнорируется, экспорт возвращает false | `vkCreatePipelineCache` после проверки заголовка, `vkGetPipelineCacheData` для снимка |
| Проверка возможностей | Версия, `glGetStringi`, лимиты, форматы, проверки полноты FBO | Перечисление extensions, `vkGetPhysicalDeviceFeatures2`, properties, format и image format queries |
| Debug | Core debug API либо `GL_KHR_debug` | `VK_EXT_debug_utils` и отдельно доступность `VK_LAYER_KHRONOS_validation` |
| Buffer | `glGenBuffers`, `glBindBuffer`, `glBufferData` | `vmaCreateBuffer` и подходящая память |
| Map, Flush, Invalidate | `glMapBufferRange`, явный flush при соответствующем map flag, `glUnmapBuffer`. Для чтения дождаться GPU и выполнить read mapping | VMA map, flush/invalidate для non-coherent памяти, unmap |
| Image | `glTexStorage2D/3D`, для MSAA возможен renderbuffer | `vmaCreateImage`, флаги типа и usage, для cube — cube-compatible |
| Image::GetView | Логический диапазон, выбор attachment через FBO. Для независимого sampling поддиапазона нужна поддержка | Ленивый `vkCreateImageView` по нормализованному ключу |
| Sampler | `glGenSamplers`, `glSamplerParameter*`, `glBindSampler` | `vkCreateSampler`, фильтры и адресация по descriptor |
| Последняя ссылка | Удаление GL-имени при подходящем current context | Уничтожение дочерних handles до родительских, освобождение allocation через VMA |

Базовая версия Vulkan закреплена на 1.1. [Требования к расширениям](rhi-extensions.md) проверяются до vkCreateDevice.
Проверяем реально включённые features и загруженные entry points. Android WSI
требует `VK_KHR_surface` и `VK_KHR_android_surface` на instance,
`VK_KHR_swapchain` на device. Отсутствие необязательного maintenance не запрещает
запуск. В режиме Auto при отсутствии обязательной поддержки пробуем GLES.

## Шейдеры, descriptors и vertex input

| RHI | OpenGL ES | Vulkan |
| --- | --- | --- |
| CreateShader | `glShaderSource` и `glCompileShader` для сгенерированного GLSL ES. Сохраняем логи | `vkCreateShaderModule` с SPIR-V |
| BindShaders | Линковка и кеш по совместимой комбинации, `glUseProgram` | Выбор стадий и `vkCmdBindPipeline` перед draw или dispatch |
| DescriptorSetLayout / PipelineLayout | Таблица имён и слотов, проверка лимитов | `vkCreateDescriptorSetLayout`, `vkCreatePipelineLayout` |
| DescriptorSet | CPU-набор удерживаемых ресурсов и диапазонов | Версия при bind, ленивый набор из пула layout, повторное использование через список свободных наборов |
| Uniform buffer | `glGetUniformBlockIndex`, `glUniformBlockBinding`, `glBindBufferRange` | `VkDescriptorBufferInfo` с offset и range |
| CombinedImageSampler | `glUniform1i` назначает unit, `glActiveTexture`, `glBindTexture`, `glBindSampler` | `VkDescriptorImageInfo` с view, sampler и ожидаемым layout |
| Storage | Слоты общего PipelineLayout подставляются в GLSL ES до компиляции. На исполнении `glBindBufferRange` для SSBO, `glBindImageTexture` для image | Storage buffer и storage image descriptors |
| Push constants | Зарезервированный блок std140, внутренний выровненный UBO range на обновление | `vkCmdPushConstants` с совместимыми layout, stage flags, offset и size |
| Vertex input | VAO, `glVertexAttribPointer` или integer-вариант, divisor | `VkPipelineVertexInputStateCreateInfo` |
| BindVertexBuffer | `glBindBuffer(GL_ARRAY_BUFFER, ...)` и установка источников атрибутов | `vkCmdBindVertexBuffers` |
| BindIndexBuffer | `glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ...)` в текущем VAO | `vkCmdBindIndexBuffer` |

### Один indexed draw

Пример для UInt16, нулевого base vertex и первого instance. Входные форматы,
шейдеры, descriptors и динамическое состояние уже заданы. Смещения binding
измеряются в байтах, firstIndex — в элементах.

```cpp
// GLES 3.0, позиция vec3 с location 0
glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride,
                      reinterpret_cast<const void*>(vertexOffsetBytes + positionOffset));
glEnableVertexAttribArray(0);
glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);
glDrawElementsInstanced(GL_TRIANGLES, indexCount, GL_UNSIGNED_SHORT,
                       reinterpret_cast<const void*>(indexOffsetBytes + firstIndex * 2),
                       instances);

// Vulkan, vertex input задан при создании пайплайна
vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer, &vertexOffsetBytes);
vkCmdBindIndexBuffer(cmd, indexBuffer, indexOffsetBytes, VK_INDEX_TYPE_UINT16);
vkCmdDrawIndexed(cmd, indexCount, instances, firstIndex, 0, 0);
```

В рабочем коде проверяем границы без переполнения, alignment и поддержку
ненулевого base vertex. `vkBindBufferMemory` связывает буфер с памятью,
а `vkCmdBindVertexBuffers` задаёт его роль в draw.

## Запись, проходы и обмен данными

| RHI | OpenGL ES | Vulkan |
| --- | --- | --- |
| Begin / End | Открыть и закрыть линейный CommandStream. GL-вызовы команд отложены до Submit | `vkBeginCommandBuffer` / `vkEndCommandBuffer` |
| BeginRendering | Выбрать FBO или framebuffer 0. `glFramebufferTexture2D`, `glFramebufferTextureLayer` либо renderbuffer, `glDrawBuffers` и проверка полноты | `vkCmdBeginRenderPass`, `VkRenderPassAttachmentBeginInfoKHR`, кеш imageless framebuffer, load/store, resolve |
| Load, Clear, Discard | Сохранить, `glClearBuffer*` нужного типа либо допустимая инвалидация. Учесть scissor и маски записи | LOAD, CLEAR, DONT_CARE |
| Viewport / scissor | `glViewport`, `glDepthRangef`, `glScissor` и включённый тест | `vkCmdSetViewport`, `vkCmdSetScissor` |
| Rasterization | `glCullFace`, `glFrontFace`, `glPolygonOffset`, topology в draw | `VkPipelineRasterizationStateCreateInfo` и `VkPipelineInputAssemblyStateCreateInfo` |
| Depth / stencil | `glDepthFunc`, `glDepthMask`, `glStencilFuncSeparate`, `glStencilOpSeparate`, masks | `VkPipelineDepthStencilStateCreateInfo` |
| Blend и запись цвета | `glBlendFuncSeparate`, `glBlendEquationSeparate`, `glColorMask` | `VkPipelineColorBlendStateCreateInfo` |
| Multisample | Samples из attachments, alpha-to-coverage и доступные masks | `VkPipelineMultisampleStateCreateInfo` |
| Draw / Dispatch | `glDrawArraysInstanced`, `glDrawElementsInstanced`, при GLES 3.1+ `glDispatchCompute` | `vkCmdDraw`, `vkCmdDrawIndexed`, `vkCmdDispatch` |
| EndRendering | При resolve `glBlitFramebuffer` по совместимым целям, затем discard через `glInvalidateFramebuffer` при допустимости | `vkCmdEndRenderPass` |
| SetBarriers | Логическое состояние, для shader writes `glMemoryBarrier` при доступности | Массивы `VkImageMemoryBarrier` и `VkBufferMemoryBarrier` в `vkCmdPipelineBarrier` |
| CopyBuffer | COPY_READ/WRITE_BUFFER, `glCopyBufferSubData` | `vkCmdCopyBuffer` |
| UploadImage | `glTexSubImage2D/3D` с корректными unpack settings, возможен PBO | Staging, `vkCmdCopyBufferToImage` |
| CopyImage / BlitImage | Совместимые read/draw FBO и `glBlitFramebuffer` с проверкой ограничений | `vkCmdCopyImage` / `vkCmdBlitImage` |
| GenerateMipmaps | `glGenerateMipmap` при поддержке | Цепочка blit с диапазонами mip и переходами |
| Readback | `glReadPixels` с pack settings в PBO, ожидание fence, read mapping | `vkCmdCopyImageToBuffer`, host dependency, completion и invalidate при необходимости |

При каждом BeginRendering переустанавливаем viewport и scissor по renderArea.
Для Reverse-Z очищаем depth значением 0.0. Полный набор обязательных dynamic
states Vulkan зависит от включённых features. Таблица показывает соответствия,
а не исчерпывающий перечень условий валидного draw. GL-вызовы вспомогательных
операций могут менять кешированное состояние, поэтому его восстанавливаем или
инвалидируем.

## Отправка и вывод

| Операция | OpenGL ES | Vulkan |
| --- | --- | --- |
| Submit | Выполнить поток, `glFenceSync` и обеспечить отправку через `glFlush` | `vkQueueSubmit`, при экранном кадре acquire wait и render-finished signal |
| Проверка completion | `glClientWaitSync` с нулевым timeout, `glDeleteSync` | `vkGetFenceStatus`, ожидание при повторном использовании занятого слота |
| Создание цели | `eglCreateWindowSurface`, `eglMakeCurrent` | `vkCreateAndroidSurfaceKHR`, surface queries, `vkCreateSwapchainKHR`, `vkGetSwapchainImagesKHR` |
| Acquire | Подготовить текущий default framebuffer | `vkAcquireNextImageKHR` с конечным ожиданием |
| Present | `eglSwapBuffers` | `vkQueuePresentKHR`, при maintenance — present fence |
| Discard, включая автоматический при уничтожении кадра | Не выполнять swap, согласовать дальнейшие load/clear | Release acquired image при maintenance либо безопасно вывести поколение из обращения |
| Resize | Уточнить размер EGLSurface, пересоздать при необходимости | Перепроверить capabilities и transform, использовать oldSwapchain для той же surface |
| Завершение вывода | Переключиться на pbuffer до `eglDestroySurface` | Дождаться безопасного освобождения WSI, удалить views, swapchain и surface |

Подробный порядок изложен в [контракте Android и Swapchain](rhi.md#presentation).
Спецификации — [OpenGL ES 3.0](https://registry.khronos.org/OpenGL/specs/es/3.0/es_spec_3.0.pdf),
[Shader Objects](https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_shader_object.html),
[динамические attachments](https://docs.vulkan.org/refpages/latest/refpages/source/VkRenderingAttachmentInfo.html)
и [Android WSI](https://docs.vulkan.org/refpages/latest/refpages/source/VK_KHR_android_surface.html).

<a id="startup-tests"></a>
## Сборка и проверка RHI

Для проверки обоих backend в Linux нужны CMake, компилятор C++20, EGL и GLES
через pkg-config (`egl` и `glesv2`), заголовки Vulkan, loader и драйвер.
Тесты проверяют запуск, выбор GLES при недоступном Vulkan, ресурсы, запись
команд, отрисовку и показ. Для тестирования Shader Objects используется отдельная сборка с `-DPOCKETSCENE_TEST_SHADER_OBJECTS=ON`.

```sh
cmake --preset dev -B build/rhi-host -DPOCKETSCENE_ENABLE_HOST_GLES=ON -DPOCKETSCENE_ENABLE_HOST_VULKAN=ON
cmake --build build/rhi-host
ctest --test-dir build/rhi-host --output-on-failure -R '^renderer[.](device|storage|execution|present|rhi)'
```

VMA поставляется в `renderer/third_party/vma`. Для совместимости с Android API 24
вызовы Vulkan загружаются через `vkGetInstanceProcAddr` и `vkGetDeviceProcAddr`.
Тест `renderer.storage.gles30` ограничивает версию Mesa до GLES 3.0 и отключает
расширения texture view. На других драйверах эти переменные могут игнорироваться.

По умолчанию Tracy выключен. Для сборки с профилированием задайте
`-DPOCKETSCENE_ENABLE_TRACY=ON` и укажите путь к исходникам через
`-DPOCKETSCENE_TRACY_ROOT=/path/to/tracy`. Без этого пути CMake ищет
установленный пакет с целью `Tracy::TracyClient`. Vulkan создаёт контекст
профилирования при поддержке timestamps на графической очереди.

При наличии Python 3, glslc, spirv-val и spirv-cross сборка автоматически
генерирует bundle из GLSL 450. Дополнительно glslangValidator проверяет
GLSL ES, если он установлен. Путь к SPIRV-Cross можно задать параметром
`-DPOCKETSCENE_SPIRV_CROSS=/path/to/spirv-cross`. Генератор сохраняет SPIR-V,
JSON, GLSL ES и заголовок в `renderer/generated/shaders` дерева сборки.
Для обновления копии в исходниках после изменения шейдеров выполните
`cmake --build build/rhi-host --target pocketscene_refresh_shaders`.
Без полного набора инструментов CMake использует `renderer/shaders/prebuilt`
и отклоняет устаревшую копию по контрольной сумме входных файлов.

Для программного Vulkan в Linux можно выбрать Lavapipe через
`VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json`, если ICD установлен
по этому пути. Тесты renderer.execution выводят время записи и завершения,
а также сохраняют gl.ppm и vk.ppm в рабочей директории теста. Тесты
renderer.present требуют VK_EXT_headless_surface. Второй запуск отключает
maintenance. Код 77 означает отсутствие нужного backend или возможности.

На Android главный экран выводит сцену. Кнопка с названием backend открывает
две независимые пробы. В debug-сборке сообщения доступны через
`adb logcat -s PocketScene PocketScene.GLES PocketScene.Vulkan`.
Слой Vulkan validation проверяется отдельно. Условия измерений и границы
проверки описаны в [разделе о миграции](rhi.md#migration).
