#pragma once

#include <cstdint>
#include <cstddef>

#ifdef _WIN32
  #ifdef VTX_SIM_BUILD_DLL
    #define VTX_API __declspec(dllexport)
  #elif defined(VTX_SIM_USE_DLL)
    #define VTX_API __declspec(dllimport)
  #else
    #define VTX_API
  #endif
#else
  #define VTX_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum VtxStandard : int32_t {
    VTX_STD_PAL = 0,
    VTX_STD_NTSC = 1
};

enum VtxQualityMode : int32_t {
    VTX_QUAL_FAST_FIELD = 0,
    VTX_QUAL_FULL_FRAME = 1
};

struct VtxSimParams {
    int32_t standard;
    int32_t quality_mode;
    float   sample_rate_hz;

    float   frequency_mhz;
    float   power_mw;
    float   fm_deviation_mhz;
    int32_t preemphasis_enabled;
    float   pa_nonlinearity;

    float   distance_m;
    float   tx_antenna_dbi;
    float   rx_antenna_dbi;
    float   obstacle_loss_db;
    float   weather_severity;
    float   jammer_level;
    int32_t manual_snr_override;
    float   manual_snr_db;
    float   multipath_amount;
    float   multipath_delay_ns;
    float   interference_level;
    float   interference_off_mhz;
    float   freq_offset_mhz;
    float   fading_depth;

    float   rx_bandwidth_mhz;
    int32_t deemphasis_enabled;
    float   sync_lock_strength;
    int32_t color_killer;
    int32_t show_vtx_osd;
    uint32_t frame_index;
};

struct VtxTelemetry {
    float   fspl_db;
    float   rx_power_dbm;
    float   noise_floor_dbm;
    float   snr_db;
    float   rssi_pct;
    float   hsync_lock_pct;
    float   burst_lock_pct;
    int32_t vsync_locked;
    int32_t color_active;
    int32_t out_width;
    int32_t out_height;
    int32_t iq_sample_count;
    float   process_time_ms;

    float   rf_spectrum_db[256];
    float   cvbs_line_v[256];
};

VTX_API void vtx_default_params(VtxSimParams* params);

typedef struct VtxSimHandle VtxSimHandle;

VTX_API VtxSimHandle* vtx_create(int32_t num_threads);
VTX_API void          vtx_destroy(VtxSimHandle* handle);

// dst_rgb24 needs >= 720*576*3 bytes
VTX_API int32_t vtx_process_rgb24(
    VtxSimHandle*       handle,
    const uint8_t*      src_rgb24,
    int32_t             src_w,
    int32_t             src_h,
    const VtxSimParams* params,
    uint8_t*            dst_rgb24,
    VtxTelemetry*       telemetry,
    float*              out_iq_cf32,
    int32_t             iq_capacity_samples
);

VTX_API void vtx_generate_test_card(uint8_t* dst_rgb24, int32_t width, int32_t height, uint32_t frame_index);

#ifdef __cplusplus
}
#endif
