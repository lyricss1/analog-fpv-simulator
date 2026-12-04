#include "vtx_sim.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static void print_usage(const char* exe) {
    std::printf(
        "Usage:\n"
        "  %s --testcard <out_prefix> [options]\n"
        "  %s --input <in.mp4> --output <out.mp4> [options]\n\n"
        "Options:\n"
        "  --std pal|ntsc          video standard (default: pal)\n"
        "  --full                  full interlaced frame\n"
        "  --power <mw>            tx power in mW\n"
        "  --dist <m>              distance in meters\n"
        "  --obstacle <db>         obstacle loss in dB\n"
        "  --weather <0..1>        rain/fog level\n"
        "  --jammer <0..1>         ew jammer level\n"
        "  --snr <db>              manual SNR override\n"
        "  --multipath <0..1>      multipath reflection\n"
        "  --interf <0..1>         2nd vtx interference\n"
        "  --interf-off <mhz>      2nd vtx offset MHz\n"
        "  --freq-off <mhz>        detune offset MHz\n"
        "  --bw <mhz>              rx bandwidth MHz\n"
        "  --no-osd                hide OSD\n"
        "  --iq-out <file.cf32>    dump raw complex float32 IQ\n",
        exe, exe
    );
}

static bool write_ppm(const char* path, const uint8_t* rgb, int w, int h) {
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    std::fwrite(rgb, 1, static_cast<size_t>(w) * h * 3, f);
    std::fclose(f);
    return true;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    VtxSimParams p;
    vtx_default_params(&p);

    std::string input_path, output_path, test_prefix, iq_out_path;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto need = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing arg for %s\n", name);
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--testcard") test_prefix = need("--testcard");
        else if (arg == "--input") input_path = need("--input");
        else if (arg == "--output") output_path = need("--output");
        else if (arg == "--iq-out") iq_out_path = need("--iq-out");
        else if (arg == "--std") p.standard = (std::string(need("--std")) == "ntsc") ? VTX_STD_NTSC : VTX_STD_PAL;
        else if (arg == "--full") p.quality_mode = VTX_QUAL_FULL_FRAME;
        else if (arg == "--power") p.power_mw = std::strtof(need("--power"), nullptr);
        else if (arg == "--dist") p.distance_m = std::strtof(need("--dist"), nullptr);
        else if (arg == "--obstacle") p.obstacle_loss_db = std::strtof(need("--obstacle"), nullptr);
        else if (arg == "--weather") p.weather_severity = std::strtof(need("--weather"), nullptr);
        else if (arg == "--jammer") p.jammer_level = std::strtof(need("--jammer"), nullptr);
        else if (arg == "--snr") { p.manual_snr_override = 1; p.manual_snr_db = std::strtof(need("--snr"), nullptr); }
        else if (arg == "--multipath") p.multipath_amount = std::strtof(need("--multipath"), nullptr);
        else if (arg == "--interf") p.interference_level = std::strtof(need("--interf"), nullptr);
        else if (arg == "--interf-off") p.interference_off_mhz = std::strtof(need("--interf-off"), nullptr);
        else if (arg == "--freq-off") p.freq_offset_mhz = std::strtof(need("--freq-off"), nullptr);
        else if (arg == "--bw") p.rx_bandwidth_mhz = std::strtof(need("--bw"), nullptr);
        else if (arg == "--no-osd") p.show_vtx_osd = 0;
        else if (arg == "-h" || arg == "--help") { print_usage(argv[0]); return 0; }
    }

    VtxSimHandle* sim = vtx_create(0);
    int w = 720;
    int h = (p.standard == VTX_STD_PAL) ? 576 : 480;
    std::vector<uint8_t> src(static_cast<size_t>(w) * h * 3);
    std::vector<uint8_t> dst(static_cast<size_t>(w) * h * 3);
    std::vector<float> iq_buf;
    if (!iq_out_path.empty()) iq_buf.resize(2000000);

    if (!test_prefix.empty()) {
        vtx_generate_test_card(src.data(), w, h, 12);
        VtxTelemetry tel{};
        int iq_n = vtx_process_rgb24(
            sim, src.data(), w, h, &p, dst.data(), &tel,
            iq_buf.empty() ? nullptr : iq_buf.data(),
            static_cast<int>(iq_buf.size() / 2)
        );
        write_ppm((test_prefix + "_orig.ppm").c_str(), src.data(), w, h);
        write_ppm((test_prefix + "_vrx.ppm").c_str(), dst.data(), tel.out_width, tel.out_height);
        if (!iq_out_path.empty() && iq_n > 0) {
            FILE* fiq = std::fopen(iq_out_path.c_str(), "wb");
            if (fiq) {
                std::fwrite(iq_buf.data(), sizeof(float) * 2, static_cast<size_t>(iq_n), fiq);
                std::fclose(fiq);
            }
        }
        std::printf("done in %.2f ms | snr %.1f dB | hsync %.1f%%\n", tel.process_time_ms, tel.snr_db, tel.hsync_lock_pct);
        vtx_destroy(sim);
        return 0;
    }

    if (input_path.empty() || output_path.empty()) {
        print_usage(argv[0]);
        vtx_destroy(sim);
        return 1;
    }

    double fps = (p.standard == VTX_STD_PAL) ? 25.0 : 29.97;
    {
        std::string probe_cmd = "ffprobe -v error -select_streams v:0 -show_entries stream=r_frame_rate -of default=noprint_wrappers=1:nokey=1 \"" + input_path + "\"";
        FILE* fp = _popen(probe_cmd.c_str(), "r");
        if (fp) {
            char buf[128] = {};
            if (std::fgets(buf, sizeof(buf), fp)) {
                int num = 0, den = 1;
                if (std::sscanf(buf, "%d/%d", &num, &den) == 2 && den > 0 && num > 0)
                    fps = static_cast<double>(num) / static_cast<double>(den);
                else if (std::sscanf(buf, "%d", &num) == 1 && num > 0)
                    fps = static_cast<double>(num);
            }
            _pclose(fp);
        }
    }

    std::string dec_cmd = "ffmpeg -v error -i \"" + input_path + "\" -vf \"scale=" + std::to_string(w) + ":" + std::to_string(h) + ":flags=bilinear\" -f rawvideo -pix_fmt rgb24 -";
    std::string enc_cmd = "ffmpeg -y -v error -f rawvideo -pix_fmt rgb24 -s " + std::to_string(w) + "x" + std::to_string(h)
        + " -r " + std::to_string(fps) + " -i - -i \"" + input_path + "\" -map 0:v -map 1:a? -c:v libx264 -pix_fmt yuv420p -crf 18 -c:a copy \"" + output_path + "\"";

    FILE* f_in = _popen(dec_cmd.c_str(), "rb");
    FILE* f_out = _popen(enc_cmd.c_str(), "wb");
    if (!f_in || !f_out) {
        std::fprintf(stderr, "cant open ffmpeg pipes\n");
        if (f_in) _pclose(f_in);
        if (f_out) _pclose(f_out);
        vtx_destroy(sim);
        return 3;
    }

    FILE* f_iq = iq_out_path.empty() ? nullptr : std::fopen(iq_out_path.c_str(), "wb");

    size_t frame_bytes = static_cast<size_t>(w) * h * 3;
    uint32_t frame_idx = 0;
    double total_ms = 0.0;
    while (std::fread(src.data(), 1, frame_bytes, f_in) == frame_bytes) {
        p.frame_index = frame_idx++;
        VtxTelemetry tel{};
        int iq_n = vtx_process_rgb24(
            sim, src.data(), w, h, &p, dst.data(), &tel,
            f_iq ? iq_buf.data() : nullptr,
            f_iq ? static_cast<int>(iq_buf.size() / 2) : 0
        );
        std::fwrite(dst.data(), 1, frame_bytes, f_out);
        if (f_iq && iq_n > 0) std::fwrite(iq_buf.data(), sizeof(float) * 2, static_cast<size_t>(iq_n), f_iq);
        total_ms += tel.process_time_ms;
        if (frame_idx % 25 == 0) {
            std::printf("frame %u | %.2f ms | snr %.1f\r", frame_idx, total_ms / frame_idx, tel.snr_db);
            std::fflush(stdout);
        }
    }
    std::printf("\ndone %u frames (avg %.2f ms)\n", frame_idx, frame_idx ? total_ms / frame_idx : 0.0);

    if (f_iq) std::fclose(f_iq);
    _pclose(f_in);
    _pclose(f_out);
    vtx_destroy(sim);
    return 0;
}
