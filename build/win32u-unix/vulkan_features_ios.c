/* LGPL-2.1-or-later: part of the Wine unix side (see docs/LICENSING.md). */
/*
 * vkCreateDevice without the core features the driver does not have.
 *
 * Some games ask vkCreateDevice for a core feature (VkPhysicalDeviceFeatures)
 * that vkGetPhysicalDeviceFeatures reported as missing. A driver must then
 * fail with VK_ERROR_FEATURE_NOT_PRESENT, and Mesa's runtime (KosmicKrisp) and
 * MoltenVK both do. No Man's Sky (275850) warns that the Apple GPU "does not
 * support wide lines", still enables wideLines, and stops at "Failed to create
 * device chain". On Windows its drivers all have wideLines, so the game never
 * meets that failure there.
 *
 * vulkan_ios.c hands win32u this file's vkGetInstanceProcAddr, which returns
 * madeira_vk_create_device for "vkCreateDevice". It clears each requested core
 * feature the physical device does not report, in pEnabledFeatures and in any
 * VkPhysicalDeviceFeatures2 in the pNext chain, calls the driver, and puts the
 * caller's values back. Each cleared feature is logged ([vk-features]). A
 * feature the driver has is never touched, nor any extension feature struct.
 * env.MADEIRA_VK_FEATURE_FILTER = 0 passes the request through as before.
 *
 * Only the dropped feature changes: a game that then draws a line wider than
 * 1.0 gets 1.0-wide lines (the driver's lineWidthRange), which is what the
 * game's own warning already accepted.
 */

/* VkPhysicalDeviceFeatures in declaration order: 55 VkBool32 members. */
static const char *const madeira_vk_feature_names[] =
{
    "robustBufferAccess", "fullDrawIndexUint32", "imageCubeArray", "independentBlend",
    "geometryShader", "tessellationShader", "sampleRateShading", "dualSrcBlend", "logicOp",
    "multiDrawIndirect", "drawIndirectFirstInstance", "depthClamp", "depthBiasClamp",
    "fillModeNonSolid", "depthBounds", "wideLines", "largePoints", "alphaToOne",
    "multiViewport", "samplerAnisotropy", "textureCompressionETC2",
    "textureCompressionASTC_LDR", "textureCompressionBC", "occlusionQueryPrecise",
    "pipelineStatisticsQuery", "vertexPipelineStoresAndAtomics", "fragmentStoresAndAtomics",
    "shaderTessellationAndGeometryPointSize", "shaderImageGatherExtended",
    "shaderStorageImageExtendedFormats", "shaderStorageImageMultisample",
    "shaderStorageImageReadWithoutFormat", "shaderStorageImageWriteWithoutFormat",
    "shaderUniformBufferArrayDynamicIndexing", "shaderSampledImageArrayDynamicIndexing",
    "shaderStorageBufferArrayDynamicIndexing", "shaderStorageImageArrayDynamicIndexing",
    "shaderClipDistance", "shaderCullDistance", "shaderFloat64", "shaderInt64", "shaderInt16",
    "shaderResourceResidency", "shaderResourceMinLod", "sparseBinding", "sparseResidencyBuffer",
    "sparseResidencyImage2D", "sparseResidencyImage3D", "sparseResidency2Samples",
    "sparseResidency4Samples", "sparseResidency8Samples", "sparseResidency16Samples",
    "sparseResidencyAliased", "variableMultisampleRate", "inheritedQueries",
};

#define MADEIRA_VK_FEATURE_COUNT (sizeof(VkPhysicalDeviceFeatures) / sizeof(VkBool32))
_Static_assert( sizeof(madeira_vk_feature_names) / sizeof(madeira_vk_feature_names[0]) == MADEIRA_VK_FEATURE_COUNT,
                "one name per VkPhysicalDeviceFeatures member" );

/* At most two feature sets per call: pEnabledFeatures and one VkPhysicalDeviceFeatures2
 * (the spec allows only one of them; a second Features2 is left as it is). */
struct madeira_vk_feature_undo
{
    VkBool32 *set[2];
    VkBool32 saved[2][MADEIRA_VK_FEATURE_COUNT];
    unsigned int count;
};

/* Clears in `requested` every feature `supported` lacks, remembering the old values in
 * `undo`. Returns how many it cleared and, when `log` is set, logs each one. */
static unsigned int madeira_vk_clear_unsupported( VkPhysicalDeviceFeatures *requested,
                                                  const VkPhysicalDeviceFeatures *supported,
                                                  struct madeira_vk_feature_undo *undo, int log )
{
    VkBool32 *req = (VkBool32 *)requested;
    const VkBool32 *sup = (const VkBool32 *)supported;
    unsigned int i, cleared = 0;

    if (undo->count >= 2) return 0;
    memcpy( undo->saved[undo->count], req, sizeof(*requested) );
    undo->set[undo->count++] = req;
    for (i = 0; i < MADEIRA_VK_FEATURE_COUNT; i++)
    {
        if (!req[i] || sup[i]) continue;
        req[i] = VK_FALSE;
        cleared++;
        if (log) dprintf( 2, "[vk-features] vkCreateDevice: %s requested but not supported by the driver; "
                             "left out (env.MADEIRA_VK_FEATURE_FILTER = 0 keeps it)\n", madeira_vk_feature_names[i] );
    }
    return cleared;
}

static void madeira_vk_restore_features( struct madeira_vk_feature_undo *undo )
{
    while (undo->count)
    {
        undo->count--;
        memcpy( undo->set[undo->count], undo->saved[undo->count], sizeof(VkPhysicalDeviceFeatures) );
    }
}

/* Applies the filter to a device create info in place. Returns the number cleared. */
static unsigned int madeira_vk_filter_create_info( VkDeviceCreateInfo *info, const VkPhysicalDeviceFeatures *supported,
                                                   struct madeira_vk_feature_undo *undo, int log )
{
    VkBaseOutStructure *next;
    unsigned int cleared = 0;

    if (info->pEnabledFeatures)
        cleared += madeira_vk_clear_unsupported( (VkPhysicalDeviceFeatures *)info->pEnabledFeatures, supported, undo, log );
    for (next = (VkBaseOutStructure *)info->pNext; next; next = next->pNext)
    {
        if (next->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) continue;
        cleared += madeira_vk_clear_unsupported( &((VkPhysicalDeviceFeatures2 *)next)->features, supported, undo, log );
    }
    return cleared;
}

#ifndef MADEIRA_VK_FEATURES_TEST

static PFN_vkGetInstanceProcAddr madeira_vk_real_gipa;
static PFN_vkCreateDevice madeira_vk_real_create_device;
static PFN_vkGetPhysicalDeviceFeatures madeira_vk_real_get_features;

static int madeira_vk_filter_enabled( void )
{
    const char *v = getenv( "MADEIRA_VK_FEATURE_FILTER" );
    return !v || strcmp( v, "0" );
}

static VkResult VKAPI_CALL madeira_vk_create_device( VkPhysicalDevice physical_device, const VkDeviceCreateInfo *create_info,
                                                     const VkAllocationCallbacks *allocator, VkDevice *device )
{
    struct madeira_vk_feature_undo undo = {0};
    VkPhysicalDeviceFeatures supported;
    unsigned int cleared;
    VkResult res;

    if (!madeira_vk_filter_enabled() || !madeira_vk_real_get_features)
        return madeira_vk_real_create_device( physical_device, create_info, allocator, device );

    memset( &supported, 0, sizeof(supported) );
    madeira_vk_real_get_features( physical_device, &supported );
    /* win32u copied the chain in its thunks; the caller's values come back below either way */
    cleared = madeira_vk_filter_create_info( (VkDeviceCreateInfo *)create_info, &supported, &undo, 1 );
    res = madeira_vk_real_create_device( physical_device, create_info, allocator, device );
    madeira_vk_restore_features( &undo );
    if (cleared) dprintf( 2, "[vk-features] vkCreateDevice with %u unsupported feature(s) left out -> %d\n", cleared, res );
    return res;
}

static PFN_vkVoidFunction VKAPI_CALL madeira_vk_get_instance_proc_addr( VkInstance instance, const char *name );

static PFN_vkVoidFunction madeira_vk_wrap_proc( VkInstance instance, const char *name, PFN_vkVoidFunction real )
{
    if (!real || !name) return real;
    if (!strcmp( name, "vkGetInstanceProcAddr" )) return (PFN_vkVoidFunction)madeira_vk_get_instance_proc_addr;
    if (strcmp( name, "vkCreateDevice" ) || !instance) return real;
    /* the same driver entry points serve every instance of this library */
    madeira_vk_real_create_device = (PFN_vkCreateDevice)real;
    if (!madeira_vk_real_get_features)
        madeira_vk_real_get_features = (PFN_vkGetPhysicalDeviceFeatures)madeira_vk_real_gipa( instance, "vkGetPhysicalDeviceFeatures" );
    return (PFN_vkVoidFunction)madeira_vk_create_device;
}

static PFN_vkVoidFunction VKAPI_CALL madeira_vk_get_instance_proc_addr( VkInstance instance, const char *name )
{
    return madeira_vk_wrap_proc( instance, name, madeira_vk_real_gipa( instance, name ) );
}

/* ios_vulkan_sym's result for "vkGetInstanceProcAddr": the driver's, behind the filter. */
static void *madeira_vk_wrap_symbol( const char *name, void *real )
{
    if (!real || strcmp( name, "vkGetInstanceProcAddr" )) return real;
    madeira_vk_real_gipa = (PFN_vkGetInstanceProcAddr)real;
    return (void *)madeira_vk_get_instance_proc_addr;
}

#endif /* MADEIRA_VK_FEATURES_TEST */
