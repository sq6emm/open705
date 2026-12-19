// open705 test tool (GPL-3, links JS8Call's own sources unchanged): the JS8Call reference for the open705 JS8 decoder.
//   js8ref frames <mycall> <mygrid> <selcall|-> <submode> <text>   Varicode::buildMessageFrames -> "FRAME <12 chars> <bits>" lines
//   js8ref tones  <submode> <frame12> <bits>                       JS8::encode -> 79 tone digits
//   js8ref unpack <submode> <frame12> <bits>                       DecodedText(frame, bits, submode).message()
//   js8ref dec    <submode> <capture.s16>                          the JS8Call decoder over one period of 8 kS/s s16 (upsampled
//                                                                  to 12 kS/s here): "DEC <snr> <dt> <freq> <frame> <bits> |<message>|"
// submode: 0 normal, 1 fast, 2 turbo, 4 slow, 8 ultra (Varicode::SubmodeType).
#include <QCoreApplication>
#include <QTimer>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>
#include "commons.h"
#include "JS8.hpp"
#include "JS8Submode.hpp"
#include "varicode.h"
#include "decodedtext.h"

struct dec_data dec_data;
struct specData specData;
std::mutex fftw_mutex;

static JS8::Costas::Type costas_of(int sm) { return sm == 0 ? JS8::Costas::Type::ORIGINAL : JS8::Costas::Type::MODIFIED; }

static std::vector<float> up12(const std::vector<short> &x)      // 8 -> 12 kS/s: zero-stuff x3, windowed-sinc low pass 3.8 kHz, keep every 2nd
{
    const int L = 3, M = 2, NT = 241, C = NT / 2;
    std::vector<double> h(NT);
    for (int n = 0; n < NT; n++) {
        double m = n - C, fc = 3800.0 / 24000.0, s = m == 0 ? 2 * fc : std::sin(2 * M_PI * fc * m) / (M_PI * m);
        double w = 0.42 - 0.5 * std::cos(2 * M_PI * n / (NT - 1)) + 0.08 * std::cos(4 * M_PI * n / (NT - 1));
        h[n] = s * w * L;
    }
    size_t nout = x.size() * L / M;
    std::vector<float> y(nout);
    for (size_t k = 0; k < nout; k++) {
        long p = (long)k * M;                                    // index in the 24 kS/s zero-stuffed stream
        double acc = 0;
        for (int n = 0; n < NT; n++) { long q = p - n + C; if (q < 0 || q % L) continue; long i = q / L; if (i < (long)x.size()) acc += h[n] * x[i]; }
        y[k] = (float)acc;
    }
    return y;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc < 2) { fprintf(stderr, "usage: see js8ref.cpp\n"); return 2; }
    std::string cmd = argv[1];
    if (cmd == "frames" && argc >= 7) {
        QString sel = strcmp(argv[4], "-") ? argv[4] : "";
        auto frames = Varicode::buildMessageFrames(argv[2], argv[3], sel, argv[6], false, false, atoi(argv[5]), nullptr);
        for (auto &f : frames) printf("FRAME %s %d\n", f.first.toLatin1().constData(), f.second);
        return 0;
    }
    if (cmd == "tones" && argc >= 5) {
        int tones[79];
        JS8::encode(atoi(argv[4]), JS8::Costas::array(costas_of(atoi(argv[2]))), argv[3], tones);
        for (int i = 0; i < 79; i++) printf("%d", tones[i]);
        printf("\n");
        return 0;
    }
    if (cmd == "unpack" && argc >= 5) {
        DecodedText d(QString(argv[3]), atoi(argv[4]), atoi(argv[2]));
        printf("|%s|\n", d.message().toLatin1().constData());
        return 0;
    }
    if (cmd == "dec" && argc >= 4) {
        int sm = atoi(argv[2]);
        FILE *f = fopen(argv[3], "rb");
        if (!f) { perror(argv[3]); return 1; }
        std::vector<short> x; short v;
        while (fread(&v, 2, 1, f) == 1) x.push_back(v);
        fclose(f);
        std::vector<float> y = up12(x);
        memset(&dec_data, 0, sizeof dec_data);
        int per = JS8::Submode::period(sm) * 12000;
        for (int i = 0; i < per && i < (int)y.size(); i++) { float s = y[i]; dec_data.d2[i] = (short)(s > 32767 ? 32767 : s < -32768 ? -32768 : s); }
        dec_data.params.nutc = 0; dec_data.params.nfqso = 1500; dec_data.params.newdat = true;
        dec_data.params.nfa = 200; dec_data.params.nfb = 3000; dec_data.params.kin = per;
        int bit = sm == 0 ? 1 : sm << 1;
        dec_data.params.nsubmodes = bit;
        dec_data.params.kposA = dec_data.params.kposB = dec_data.params.kposC = dec_data.params.kposE = dec_data.params.kposI = 0;
        dec_data.params.kszA = dec_data.params.kszB = dec_data.params.kszC = dec_data.params.kszE = dec_data.params.kszI = per;
        JS8::Decoder d;
        QObject::connect(&d, &JS8::Decoder::decodeEvent, [&](JS8::Event::Variant const &e) {
            if (auto p = std::get_if<JS8::Event::Decoded>(&e)) {
                DecodedText t(*p);
                printf("DEC %d %.2f %.1f %s %d |%s|\n", p->snr, p->xdt, p->frequency, p->data.c_str(), p->type, t.message().toLatin1().constData());
                fflush(stdout);
            } else if (std::get_if<JS8::Event::DecodeFinished>(&e)) {
                d.quit();
                app.quit();
            }
        });
        d.start(QThread::NormalPriority);
        QTimer::singleShot(0, [&] { d.decode(); });
        return app.exec();
    }
    fprintf(stderr, "bad command\n");
    return 2;
}
