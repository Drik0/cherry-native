// Clean-room C declaration of the Qualcomm QNN HTP interface subset and shared-buffer helpers
// used by vka_fsr4_qnn.c. Struct layouts match the documented QAIRT 2.47 C ABI so -DNX_FSR4_NPU=1
// builds need no external QNN headers.
#pragma once
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__ANDROID__) && !defined(NX_LINUX) && defined(NX_FSR4_NPU) && NX_FSR4_NPU

enum {
    // FSR 4.0.2 ML frame interpolation (1080p: Stage 1 240x144x6 -> 240x144x4 fp16, Stage 3 480x272x24 -> 480x272x5 fp16)
    VKA_FSR4_FG_S1_IN_OFF      = 0u,
    VKA_FSR4_FG_S1_IN_BYTES    = 414720u,
    VKA_FSR4_FG_S1_OUT_OFF     = 417792u,
    VKA_FSR4_FG_S1_OUT_BYTES   = 276480u,
    VKA_FSR4_FG_S3_IN_OFF      = 696320u,
    VKA_FSR4_FG_S3_IN_BYTES    = 6266880u,
    VKA_FSR4_FG_S3_OUT_OFF     = 6963200u,
    VKA_FSR4_FG_S3_OUT_BYTES   = 1305600u,
    VKA_FSR4_FG_AHB_BYTES      = 8269824u,
    VKA_FSR4_FG_STAGE_FLOW     = 0,
    VKA_FSR4_FG_STAGE_FUSE     = 1,
};

typedef struct vka_fsr4_qnn_fg vka_fsr4_qnn_fg;

vka_fsr4_qnn_fg *vka_fsr4_qnn_fg_init(const char *fsr4_dir, const char *power_mode);
void            *vka_fsr4_qnn_fg_ahb(const vka_fsr4_qnn_fg *q);
int              vka_fsr4_qnn_fg_exec(vka_fsr4_qnn_fg *q, int stage, double *out_ms);
void             vka_fsr4_qnn_fg_free(vka_fsr4_qnn_fg *q);

#ifndef NX_NPU_API_ONLY
typedef uint64_t Qnn_ErrorHandle_t;
typedef void    *Qnn_Handle_t;
typedef Qnn_Handle_t Qnn_BackendHandle_t;
typedef Qnn_Handle_t Qnn_ContextHandle_t;
typedef Qnn_Handle_t Qnn_DeviceHandle_t;
typedef Qnn_Handle_t Qnn_GraphHandle_t;
typedef Qnn_Handle_t Qnn_LogHandle_t;
typedef Qnn_Handle_t Qnn_MemHandle_t;
typedef Qnn_Handle_t Qnn_ProfileHandle_t;
typedef Qnn_Handle_t Qnn_SignalHandle_t;
typedef void    *QnnSystemContext_Handle_t;
typedef uint64_t Qnn_ContextBinarySize_t;

enum {
    QNN_DATATYPE_FLOAT_16                 = 0x0216,
    QNN_SUCCESS_CODE                      = 0,
    QNN_DEFINITION_DEFINED                = 1,
    QNN_LOG_LEVEL_ERROR                   = 1,
    QNN_LOG_LEVEL_WARN                    = 2,
    QNN_LOG_LEVEL_INFO                    = 3,
    QNN_TENSOR_VERSION_1                  = 1,
    QNN_TENSOR_VERSION_2                  = 2,
    QNN_TENSORMEMTYPE_RAW                 = 0,
    QNN_TENSORMEMTYPE_MEMHANDLE           = 1,
    QNN_TENSOR_DATA_FORMAT_FLAT_BUFFER    = 0,
    QNN_MEM_TYPE_CUSTOM                   = 2,
    QNN_HTP_MEM_SHARED_BUFFER             = 1,
    QNN_DEVICE_CONFIG_OPTION_CUSTOM       = 0,
    QNN_HTP_DEVICE_CONFIG_OPTION_SIGNEDPD = 2,
    QNN_HTP_DEVICE_INFRA_TYPE_PERF        = 0,
    QNN_QUANT_ENC_SCALE_OFFSET            = 0,
    QNN_QUANT_ENC_AXIS_SCALE_OFFSET       = 1,
    QNN_QUANT_ENC_BW_AXIS_SCALE_OFFSET    = 3,
};

typedef struct {
    uint32_t major, minor, patch;
} Qnn_Version_t;

typedef struct {
    Qnn_Version_t coreApiVersion;
    Qnn_Version_t backendApiVersion;
} Qnn_ApiVersion_t;

typedef struct {
    float scale;
    int32_t offset;
} Qnn_ScaleOffset_t;

typedef struct {
    uint32_t bitwidth;
    float scale;
    int32_t offset;
} Qnn_BwScaleOffset_t;

typedef struct {
    int32_t axis;
    uint32_t numScaleOffsets;
    Qnn_ScaleOffset_t *scaleOffset;
} Qnn_AxisScaleOffset_t;

typedef struct {
    uint32_t bitwidth;
    int32_t axis;
    uint32_t numElements;
    float *scales;
    int32_t *offsets;
} Qnn_BwAxisScaleOffset_t;

typedef struct {
    uint32_t *blockSize;
    Qnn_ScaleOffset_t *scaleOffset;
} Qnn_BlockEncoding_t;

typedef struct {
    float scale;
    float offset;
} Qnn_FloatScaleOffset_t;

typedef struct {
    uint32_t *blockSize;
    Qnn_FloatScaleOffset_t *floatScaleOffset;
} Qnn_FloatBlockEncoding_t;

typedef struct {
    uint32_t bitwidth;
    uint32_t *blockSize;
    Qnn_FloatScaleOffset_t *floatScaleOffset;
} Qnn_BwFloatBlockEncoding_t;

typedef struct {
    uint32_t encodingDefinition;
    uint32_t quantizationEncoding;
    union {
        Qnn_ScaleOffset_t scaleOffsetEncoding;
        Qnn_AxisScaleOffset_t axisScaleOffsetEncoding;
        Qnn_BwScaleOffset_t bwScaleOffsetEncoding;
        Qnn_BwAxisScaleOffset_t bwAxisScaleOffsetEncoding;
        Qnn_BlockEncoding_t blockEncoding;
        void *blockwiseExpansion;
        void *vectorEncoding;
        Qnn_FloatBlockEncoding_t floatBlockEncoding;
        void *bwAxisScaleOffsetMappedEncoding;
        void *bwBlockMappedEncoding;
        void *bwBlockwiseExpansionMappedEncoding;
        Qnn_BwFloatBlockEncoding_t bwFloatBlockEncoding;
        void *microScalingEncoding;
        void *arrayOfEncoding;
    };
} Qnn_QuantizeParams_t;

typedef struct {
    void *data;
    uint32_t dataSize;
} Qnn_ClientBuffer_t;

typedef struct {
    uint32_t type;
    struct {
        uint32_t numSpecifiedElements;
        uint32_t numSparseDimensions;
    } hybridCoo;
} Qnn_SparseParams_t;

typedef struct {
    uint32_t id;
    const char *name;
    uint32_t type;
    uint32_t dataFormat;
    uint32_t dataType;
    Qnn_QuantizeParams_t quantizeParams;
    uint32_t rank;
    uint32_t *dimensions;
    uint32_t memType;
    union {
        Qnn_ClientBuffer_t clientBuf;
        Qnn_MemHandle_t memHandle;
    };
} Qnn_TensorV1_t;

typedef struct {
    uint32_t id;
    const char *name;
    uint32_t type;
    uint32_t dataFormat;
    uint32_t dataType;
    Qnn_QuantizeParams_t quantizeParams;
    uint32_t rank;
    uint32_t *dimensions;
    uint32_t memType;
    union {
        Qnn_ClientBuffer_t clientBuf;
        Qnn_MemHandle_t memHandle;
        void *retrieveRaw;
    };
    uint8_t *isDynamicDimensions;
    Qnn_SparseParams_t sparseParams;
    uint8_t isProduced;
} Qnn_TensorV2_t;

typedef struct {
    uint32_t version;
    union {
        Qnn_TensorV1_t v1;
        Qnn_TensorV2_t v2;
    };
} Qnn_Tensor_t;

typedef struct {
    uint32_t numDim;
    uint32_t *dimSize;
    const char *shapeConfig;
} Qnn_MemShape_t;

typedef struct {
    Qnn_MemShape_t memShape;
    uint32_t dataType;
    uint32_t memType;
    union {
        struct { int32_t fd; } ionInfo;
        void *customInfo;
        struct { int32_t fd; void *data; } dmaBufInfo;
        void *dx12BufInfo;
    };
} Qnn_MemDescriptor_t;

typedef struct {
    uint32_t type;
    uint64_t size;
    union {
        uint32_t qurtAddress;
        struct {
            int32_t fd;
            uint64_t offset;
        } sharedBufferConfig;
        uint8_t raw[16];
    };
} QnnMemHtp_Descriptor_t;

typedef struct {
    uint32_t option;
    union {
        uint32_t socModel;
        struct { uint32_t deviceId, arch; } arch;
        struct { uint32_t deviceId; bool useSignedProcessDomain; } useSignedProcessDomain;
        struct { uint32_t deviceId; bool useSecureProcessDomain; } useSecureProcessDomain;
        struct { uint32_t deviceId; bool enableAsyncExecute; } asyncExecute;
        void *htpExtension;
    };
} QnnHtpDevice_CustomConfig_t;

typedef struct {
    uint32_t option;
    union {
        void *customConfig;
        void *hardwareInfo;
    };
} QnnDevice_Config_t;

typedef struct {
    uint32_t contextId;
    uint32_t setDcvsEnable, dcvsEnable;
    uint32_t powerMode;
    uint32_t setSleepLatency, sleepLatency;
    uint32_t setSleepDisable, sleepDisable;
    uint32_t setBusParams, busVoltageCornerMin, busVoltageCornerTarget, busVoltageCornerMax;
    uint32_t setCoreParams, coreVoltageCornerMin, coreVoltageCornerTarget, coreVoltageCornerMax;
} QnnHtpPerfInfrastructure_DcvsV3_t;

typedef struct {
    uint32_t hmxPickDefault;
    uint32_t hmxVoltageCornerMin, hmxVoltageCornerTarget, hmxVoltageCornerMax;
    uint32_t hmxPerfMode;
} QnnHtpPerfInfrastructure_HmxV2_t;

typedef struct {
    uint32_t option;
    union {
        QnnHtpPerfInfrastructure_DcvsV3_t dcvsV3Config;
        uint32_t rpcControlLatencyConfig;
        uint32_t rpcPollingTimeConfig;
        uint32_t hmxTimeoutIntervalUsConfig;
        QnnHtpPerfInfrastructure_HmxV2_t hmxV2Config;
        uint32_t raw[16];
    };
} QnnHtpPerfInfrastructure_PowerConfig_t;

enum {
    QNN_HTP_POWER_OPT_DCVS_V3             = 1,
    QNN_HTP_POWER_OPT_RPC_CONTROL_LATENCY = 2,
    QNN_HTP_POWER_OPT_RPC_POLLING_TIME    = 3,
    QNN_HTP_POWER_OPT_HMX_V2              = 5,
    QNN_HTP_POWERMODE_PERF                = 0x10,
    QNN_HTP_CLK_PERF_HIGH                 = 0,
    QNN_HTP_VCORNER_DISABLE               = 0x10,
    QNN_HTP_VCORNER_SVS                   = 0x40,
    QNN_HTP_VCORNER_NOM                   = 0x60,
    QNN_HTP_VCORNER_TURBO                 = 0x80,
    QNN_HTP_VCORNER_MAX                   = 0xA0,
    QNN_HTP_EXP_VCORNER_DISABLE           = 0,
    QNN_HTP_EXP_VCORNER_SVS               = 0x180,
    QNN_HTP_EXP_VCORNER_NOM               = 0x200,
    QNN_HTP_EXP_VCORNER_TUR               = 0x280,
    QNN_HTP_EXP_VCORNER_MAX               = 0xFFFF,
};

typedef Qnn_ErrorHandle_t (*QnnHtpPerf_CreatePowerConfigIdFn_t)(uint32_t deviceId, uint32_t coreId, uint32_t *powerConfigId);
typedef Qnn_ErrorHandle_t (*QnnHtpPerf_DestroyPowerConfigIdFn_t)(uint32_t powerConfigId);
typedef Qnn_ErrorHandle_t (*QnnHtpPerf_SetPowerConfigFn_t)(uint32_t powerConfigId, const QnnHtpPerfInfrastructure_PowerConfig_t **config);
typedef Qnn_ErrorHandle_t (*QnnHtpPerf_SetMemoryConfigFn_t)(uint32_t deviceId, uint32_t coreId, const void **config);

typedef struct {
    QnnHtpPerf_CreatePowerConfigIdFn_t createPowerConfigId;
    QnnHtpPerf_DestroyPowerConfigIdFn_t destroyPowerConfigId;
    QnnHtpPerf_SetPowerConfigFn_t setPowerConfig;
    QnnHtpPerf_SetMemoryConfigFn_t setMemoryConfig;
} QnnHtpDevice_PerfInfrastructure_t;

typedef struct {
    uint32_t infraType;
    union {
        QnnHtpDevice_PerfInfrastructure_t perfInfra;
    };
} QnnHtpDevice_Infrastructure_t;

typedef void (*QnnLog_Callback_t)(const char *fmt, uint32_t level, uint64_t timestamp, va_list args);

typedef struct {
    const char *graphName;
    uint32_t numGraphInputs;
    Qnn_Tensor_t *graphInputs;
    uint32_t numGraphOutputs;
    Qnn_Tensor_t *graphOutputs;
} QnnSystemContext_GraphInfoV1_t;

typedef struct {
    const char *graphName;
    uint32_t numGraphInputs;
    Qnn_Tensor_t *graphInputs;
    uint32_t numGraphOutputs;
    Qnn_Tensor_t *graphOutputs;
    uint32_t numUpdateableTensors;
    Qnn_Tensor_t *updateableTensors;
} QnnSystemContext_GraphInfoV2_t;

typedef struct {
    const char *graphName;
    uint32_t numGraphInputs;
    Qnn_Tensor_t *graphInputs;
    uint32_t numGraphOutputs;
    Qnn_Tensor_t *graphOutputs;
    uint32_t numUpdateableTensors;
    Qnn_Tensor_t *updateableTensors;
    uint32_t graphBlobInfoSize;
    void *graphBlobInfo;
    uint32_t startOpIndex;
    uint32_t endOpIndex;
} QnnSystemContext_GraphInfoV3_t;

typedef struct {
    uint32_t version;
    union {
        QnnSystemContext_GraphInfoV1_t graphInfoV1;
        QnnSystemContext_GraphInfoV2_t graphInfoV2;
        QnnSystemContext_GraphInfoV3_t graphInfoV3;
    };
} QnnSystemContext_GraphInfo_t;

typedef struct {
    uint32_t backendId;
    const char *buildId;
    Qnn_Version_t coreApiVersion;
    Qnn_Version_t backendApiVersion;
    const char *socVersion;
    Qnn_Version_t hwInfoBlobVersion;
    Qnn_Version_t contextBlobVersion;
    uint32_t hwInfoBlobSize;
    void *hwInfoBlob;
    uint64_t contextBlobSize;
    uint32_t numContextTensors;
    Qnn_Tensor_t *contextTensors;
    uint32_t numGraphs;
    QnnSystemContext_GraphInfo_t *graphs;
} QnnSystemContext_BinaryInfoV1_t;

typedef struct {
    uint32_t backendId;
    const char *buildId;
    Qnn_Version_t coreApiVersion;
    Qnn_Version_t backendApiVersion;
    const char *socVersion;
    Qnn_Version_t hwInfoBlobVersion;
    Qnn_Version_t contextBlobVersion;
    uint32_t hwInfoBlobSize;
    void *hwInfoBlob;
    uint64_t contextBlobSize;
    uint32_t numContextTensors;
    Qnn_Tensor_t *contextTensors;
    uint32_t numGraphs;
    QnnSystemContext_GraphInfo_t *graphs;
    void *platformInfo;
} QnnSystemContext_BinaryInfoV2_t;

typedef struct {
    uint32_t backendId;
    const char *buildId;
    Qnn_Version_t coreApiVersion;
    Qnn_Version_t backendApiVersion;
    const char *socVersion;
    Qnn_Version_t contextBlobVersion;
    uint64_t contextBlobSize;
    uint32_t numContextTensors;
    Qnn_Tensor_t *contextTensors;
    uint32_t numGraphs;
    QnnSystemContext_GraphInfo_t *graphs;
    void *platformInfo;
    uint32_t contextMetadataSize;
    void *contextMetadata;
    uint32_t socModel;
} QnnSystemContext_BinaryInfoV3_t;

typedef struct {
    uint32_t version;
    union {
        QnnSystemContext_BinaryInfoV1_t contextBinaryInfoV1;
        QnnSystemContext_BinaryInfoV2_t contextBinaryInfoV2;
        QnnSystemContext_BinaryInfoV3_t contextBinaryInfoV3;
    };
} QnnSystemContext_BinaryInfo_t;

typedef struct {
    Qnn_ErrorHandle_t (*systemContextCreate)(QnnSystemContext_Handle_t *sysCtxHandle);
    Qnn_ErrorHandle_t (*systemContextGetBinaryInfo)(QnnSystemContext_Handle_t sysCtxHandle, void *binaryBuffer, uint64_t binaryBufferSize,
                                                    const QnnSystemContext_BinaryInfo_t **binaryInfo, Qnn_ContextBinarySize_t *binaryInfoSize);
    Qnn_ErrorHandle_t (*systemContextGetMetaData)(QnnSystemContext_Handle_t sysCtxHandle, const void *binaryBuffer, uint64_t binaryBufferSize,
                                                  const QnnSystemContext_BinaryInfo_t **binaryInfo);
    Qnn_ErrorHandle_t (*systemContextFree)(QnnSystemContext_Handle_t sysCtxHandle);
    void (*reserved_slot[22])(void);
} QnnSystemInterface_ImplV1_11_t;

typedef struct {
    uint32_t backendId;
    const char *providerName;
    Qnn_Version_t systemApiVersion;
    union {
        QnnSystemInterface_ImplV1_11_t v1_11;
    };
} QnnSystemInterface_t;

typedef struct {
    void (*propertyHasCapability)(void);
    Qnn_ErrorHandle_t (*backendCreate)(Qnn_LogHandle_t logger, const void **config, Qnn_BackendHandle_t *backend);
    void (*backendSetConfig)(void);
    void (*backendGetApiVersion)(void);
    void (*backendGetBuildId)(void);
    void (*backendRegisterOpPackage)(void);
    void (*backendGetSupportedOperations)(void);
    void (*backendValidateOpConfig)(void);
    Qnn_ErrorHandle_t (*backendFree)(Qnn_BackendHandle_t backend);
    void (*contextCreate)(void);
    void (*contextSetConfig)(void);
    void (*contextGetBinarySize)(void);
    void (*contextGetBinary)(void);
    Qnn_ErrorHandle_t (*contextCreateFromBinary)(Qnn_BackendHandle_t backend, Qnn_DeviceHandle_t device, const void **config, const void *binaryBuffer,
                                                 Qnn_ContextBinarySize_t binaryBufferSize, Qnn_ContextHandle_t *context, Qnn_ProfileHandle_t profile);
    Qnn_ErrorHandle_t (*contextFree)(Qnn_ContextHandle_t context, Qnn_ProfileHandle_t profile);
    void (*graphCreate)(void);
    void (*graphCreateSubgraph)(void);
    void (*graphSetConfig)(void);
    void (*graphAddNode)(void);
    void (*graphFinalize)(void);
    Qnn_ErrorHandle_t (*graphRetrieve)(Qnn_ContextHandle_t contextHandle, const char *graphName, Qnn_GraphHandle_t *graphHandle);
    Qnn_ErrorHandle_t (*graphExecute)(Qnn_GraphHandle_t graphHandle, const Qnn_Tensor_t *inputs, uint32_t numInputs,
                                      Qnn_Tensor_t *outputs, uint32_t numOutputs, Qnn_ProfileHandle_t profileHandle, Qnn_SignalHandle_t signalHandle);
    void (*graphExecuteAsync)(void);
    void (*tensorCreateContextTensor)(void);
    void (*tensorCreateGraphTensor)(void);
    Qnn_ErrorHandle_t (*logCreate)(QnnLog_Callback_t callback, uint32_t maxLogLevel, Qnn_LogHandle_t *logger);
    void (*logSetLogLevel)(void);
    Qnn_ErrorHandle_t (*logFree)(Qnn_LogHandle_t logger);
    void (*profile_slots[7])(void);
    Qnn_ErrorHandle_t (*memRegister)(Qnn_ContextHandle_t context, const Qnn_MemDescriptor_t *memDescriptors, uint32_t numDescriptors, Qnn_MemHandle_t *memHandles);
    Qnn_ErrorHandle_t (*memDeRegister)(const Qnn_MemHandle_t *memHandles, uint32_t numHandles);
    void (*deviceGetPlatformInfo)(void);
    void (*deviceFreePlatformInfo)(void);
    Qnn_ErrorHandle_t (*deviceGetInfrastructure)(const QnnHtpDevice_Infrastructure_t **deviceInfra);
    Qnn_ErrorHandle_t (*deviceCreate)(Qnn_LogHandle_t logger, const QnnDevice_Config_t **config, Qnn_DeviceHandle_t *device);
    void (*deviceSetConfig)(void);
    void (*deviceGetInfo)(void);
    Qnn_ErrorHandle_t (*deviceFree)(Qnn_DeviceHandle_t device);
    void (*tail_slots[28])(void);
} QnnInterface_ImplV2_36_t;

typedef struct {
    uint32_t backendId;
    const char *providerName;
    Qnn_ApiVersion_t apiVersion;
    union {
        QnnInterface_ImplV2_36_t v2_36;
    };
} QnnInterface_t;

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(Qnn_ScaleOffset_t) == 8, "Qnn_ScaleOffset_t size");
_Static_assert(sizeof(Qnn_QuantizeParams_t) == 40, "Qnn_QuantizeParams_t size");
_Static_assert(sizeof(Qnn_SparseParams_t) == 12, "Qnn_SparseParams_t size");
_Static_assert(sizeof(QnnMemHtp_Descriptor_t) == 32, "QnnMemHtp_Descriptor_t size");
_Static_assert(sizeof(QnnHtpPerfInfrastructure_PowerConfig_t) == 68, "QnnHtpPerfInfrastructure_PowerConfig_t size");
_Static_assert(sizeof(QnnSystemInterface_ImplV1_11_t) == 26 * sizeof(void *), "QnnSystemInterface_ImplV1_11_t size");
_Static_assert(sizeof(QnnInterface_ImplV2_36_t) == 72 * sizeof(void *), "QnnInterface_ImplV2_36_t size");
#endif

#endif // NX_NPU_API_ONLY

#endif // NX_FSR4_NPU
