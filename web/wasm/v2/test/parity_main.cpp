#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

#include "parity_data.h"
#include "voice_v2_engine.h"
#include "voice_v2_model_weights.h"

int main()
{
    if (voice_v2_init() != 0) {
        std::fprintf(stderr, "voice_v2_init failed\n");
        return 1;
    }
    voice_v2_reset();

    float output[V2_PARITY_SAMPLES]{};
    float gains[V2_BINS]{};
    const auto started = std::chrono::steady_clock::now();

    for (int offset = 0; offset < V2_PARITY_SAMPLES; offset += V2_HOP) {
        float input_hop[V2_HOP]{};
        float output_hop[V2_HOP]{};
        for (int i = 0; i < V2_HOP && (offset + i) < V2_PARITY_SAMPLES; ++i) {
            input_hop[i] = v2_parity_input[offset + i];
        }
        const int produced = voice_v2_process_hop(1, input_hop, output_hop, gains);
        if (produced < 0) {
            std::fprintf(stderr, "voice_v2_process_hop failed: %d\n", produced);
            return 1;
        }
        for (int i = 0; i < V2_HOP && (offset + i) < V2_PARITY_SAMPLES; ++i) {
            output[offset + i] = output_hop[i];
        }
    }

    const auto finished = std::chrono::steady_clock::now();
    double max_abs = 0.0;
    double sum_sq_err = 0.0;
    double sum_sq_ref = 0.0;
    for (int i = 0; i < V2_PARITY_SAMPLES; ++i) {
        const double err = static_cast<double>(output[i]) - static_cast<double>(v2_parity_expected[i]);
        max_abs = std::max(max_abs, std::abs(err));
        sum_sq_err += err * err;
        sum_sq_ref += static_cast<double>(v2_parity_expected[i]) * static_cast<double>(v2_parity_expected[i]);
    }

    const double elapsed = std::chrono::duration<double>(finished - started).count();
    const double audio_seconds = static_cast<double>(V2_PARITY_SAMPLES) / static_cast<double>(V2_SAMPLE_RATE);
    const double rel = std::sqrt(sum_sq_err / std::max(sum_sq_ref, 1.0e-20));
    const double rtf = elapsed / audio_seconds;
    std::printf("max_abs %.9g\nrelative_rms %.9g\nrtf %.6f\n", max_abs, rel, rtf);

    return (max_abs < 2.0e-4 && rel < 2.0e-4) ? 0 : 2;
}
