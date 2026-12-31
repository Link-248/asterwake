# Host functions that prepare/rewrite/arm32_thunks.py cannot call on its own for a 32-bit game (read by it)

# These call 64-bit SDK code, or stand for something only 64-bit games need: the game's own 32-bit SDK does them
LEFT = {
    r'_ZN2nn4diag(16GetAllModuleInfo|40GetRequiredBufferSizeForGetAllModuleInfo).*': 'the list has other entries; the SDK makes it itself from the kernel\'s answers',
    r'_ZN2nn7nlibsdk4heap14TlsHeapCentral9AllocPhy_E.*': 'wraps the SDK function of the same name',
    r'_ZN2nn5codec\w*(HardwareOpus(MultiStream)?DecoderManager|DataToHardwareOpus|ExecuteHardwareOpus|DataFromHardwareOpus|DecodeRequestCount|DecoderFrameDuration)\w*': 'decoder managers came with SDK 21; the host calls the 64-bit software decoder for them',
    r'_ZN2nn3jit.*': 'code made at run time is 64-bit code for the host',
    r'_ZN2nn3mem17StandardAllocator8AllocateE.*': 'wraps the SDK function of the same name',
    r'_ZN2nn6fontll18ScalableFontEngine.*': 'wraps the SDK functions of the same names',
    r'_ZN2nn5audio(30GetAudioRendererWorkBufferSize|17OpenAudioRenderer|18CloseAudioRenderer|6server).*': 'the renderer inside the 64-bit SDK; the SDK asks the audio service instead (hle_audren_svc.c)',
    r'_ZN2nn2pl\d+GetBuiltInFontData\w*Ounce.*': 'Switch 2 only',
    r'glslcCompile': 'wraps the SDK function of the same name',
    r'_ZN2nn5codec\w*NS_2gs16NativeSyncHandleE': 'Switch 2 only, and no Switch 2 game is 32-bit',
    r'_ZN2nn2os32SetMemoryAllocatorForThreadLocal.*': 'Unreal on the host\'s allocator, 64-bit only',
}

# A kind for single parameters (arm32_thunks.py): P where the host does not look at the words, A<n> an array of argument n's length
KINDS = {
    'nvnCommandBufferBindVertexBuffers': {3: 'G2'},
    'nvnCommandBufferBindTransformFeedbackBuffers': {3: 'G2'},
    'nvnCommandBufferBindUniformBuffers': {4: 'G3'},
    'nvnCommandBufferBindStorageBuffers': {4: 'G3'},
    '_ZN2nn5audio18StartOutputStreamsEPKPNS0_16OutputStreamTypeEi': {0: 'A1'},
    '_ZN2nn5audio17StopOutputStreamsEPKPNS0_16OutputStreamTypeEi': {0: 'A1'},
    '_ZN2nn2fs6CommitEPKPKci': {0: 'A1'},
    '_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKcm': {3: 'P'},
    '_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKDsm': {3: 'P'},
    'nvnCommandBufferSetRenderTargets': {2: 'A1', 3: 'A1'},
    '_ZN2nn4diag27GetReadOnlyDataSectionRangeEPmS1_m': {0: 'Q', 1: 'Q', 2: 'P'},
    'nvnDeviceWalkDebugDatabase': {2: 'C'},
    'nvnDeviceInstallDebugCallback': {1: 'C'},
    'nvnCommandBufferSetMemoryCallback': {1: 'C'},
    'nvnDirtyTileMapParametersGetTexture': {1: 'Q', 2: 'Q'},
    '_ZN2nn5swkbd14InlineKeyboard24SetDecidedCancelCallbackEPFvvE': {1: 'C'},
    '_ZN2nn5swkbd14InlineKeyboard27SetFinishedKeyboardCallbackEPFvvE': {1: 'C'},
    '_ZN2nn5swkbd14InlineKeyboard29SetFinishedInitializeCallbackEPFvvE': {1: 'C'},
    '_ZN2nn5swkbd14InlineKeyboard31SetReleasedUserWordInfoCallbackEPFvvE': {1: 'C'},
}

# Written by hand in runtime/guest/arm32_custom.c
CUSTOM = {
    '_ZN2nn5swkbd12ShowKeyboardEPNS0_6StringERKNS0_15ShowKeyboardArgE': 'custom_show_keyboard',
    '_ZN2nn5swkbd12ShowKeyboardEPNS0_6StringERKNS0_15ShowKeyboardArgENS0_7TriggerE': 'custom_show_keyboard',
    '_ZN2nn5swkbd14InlineKeyboard23SetDecidedEnterCallbackEPFvPKNS0_15DecidedEnterArgEE': 'custom_keyboard_text',
    '_ZN2nn5swkbd14InlineKeyboard24SetChangedStringCallbackEPFvPKNS0_16ChangedStringArgEE': 'custom_keyboard_text',
    '_ZN2nn2pl13GetSharedFontEPiPNS0_14SharedFontDataEiNS_8settings12LanguageCodeE': 'custom_shared_fonts',
    '_ZN2nn2pl30GetSharedFontInOrderOfPriorityEPiPNS0_14SharedFontTypeEPPKvPmiNS_8settings12LanguageCodeE': 'custom_font_lists',
    '_ZN2nn2pl20GetSharedFontAddressENS0_14SharedFontTypeE': 'custom_font_address',
    '_ZN2nn2pl18GetBuiltInFontDataEPNS0_17BuiltInFontDataNxENS0_17BuiltInFontTypeNxEb': 'custom_built_in_font',
    '_ZN2nn2pl21GetBuiltInFontDataSetEPiPNS0_17BuiltInFontDataNxEPKNS0_17BuiltInFontTypeNxEiNS_8settings12LanguageCodeEb': 'custom_built_in_fonts',
    '_ZN2nn5prepo10PlayReport4SendERKNS_7account3UidE': 'custom_prepo_send',
    'nvnBootstrapLoader': 'custom_function_by_name0',
    'nvnDeviceGetProcAddress': 'custom_function_by_name1',
    'nvnWindowBuilderSetTextures': 'custom_window_textures',
    'nvnProgramSetShaders': 'custom_program_shaders',
    'nvnProgramSetShadersExt': 'custom_program_shaders_ext',
    'nvnMemoryPoolMapVirtual': 'custom_map_virtual',
}

# Objects with pointers or sizes in them. Fields in order: p pointer, z size (8 bytes for the host, 4 for the game), w 4 bytes, l 8 bytes (aligned to 8 on both sides)
OBJECTS = {
    'gbuf': 'ppzzp',   # nn::audio::AudioOutBuffer: next, data, buffer size, data size, tag (hle_audio.c)
}

STRUCT_RESULTS = {'os_stats': 24, 'os_format': 12, 'cv_pref': 24, 'chat_uid_t': 16}

NAMES = {'_ZN2nn2vi15GetNativeWindowEPPvPKNS0_5LayerE': '_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE'}


def _opus():
    """The hardware Opus decoder's functions (the hwopus service) and the SDK's software decoder with the same parameters, which decodes in the same memory: a 32-bit game gets that one
    directly, where hle_codec.c calls it for a 64-bit game. The hardware form's last parameter, an option, is left over in a register or on the stack and does no harm."""
    def name(function, kind, before, after, const=''):
        own = f'P{const}NS0_{len(kind)}{kind}E' if kind else ''
        return f'_ZN2nn5codec{len(function)}{function}E{own}{before}{after}'
    pairs = {}
    for ms, sizes, more in (('', 'ii', ''), ('MultiStream', 'iiii', 'PKh')):
        soft, hard = f'Opus{ms}Decoder', f'HardwareOpus{ms}Decoder'
        pairs[name(f'Get{hard}WorkBufferSize', '', sizes, '')] = pairs[name(f'Get{hard}WorkBufferSize', '', sizes, 'i')] = name(f'Get{soft}WorkBufferSize', '', sizes, '')
        pairs[name(f'Initialize{hard}', hard + 'Type', sizes, more + 'Pvmi')] = name(f'Initialize{soft}', soft + 'Type', sizes, more + 'Pvm')
        pairs[name(f'DecodeOpus{ms}InterleavedWithHardware', hard + 'Type', 'PmPiPsmPKvm', '')] = name(f'DecodeOpus{ms}Interleaved', soft + 'Type', 'PmPiPsmPKvm', '')
        for verb in ('Finalize', 'Reset'): pairs[name(verb + hard, hard + 'Type', '', '')] = name(verb + soft, soft + 'Type', '', '')
        for what in ('SampleRate', 'ChannelCount', *(('TotalStreamCount', 'StereoStreamCount') if ms else ())):
            pairs[name(f'Get{hard}{what}', hard + 'Type', '', '', 'K')] = name(f'Get{soft}{what}', soft + 'Type', '', '', 'K')
    return pairs


# Bound to a function of the SDK's own instead of the host's, by host name
STANDS_IN = _opus()
