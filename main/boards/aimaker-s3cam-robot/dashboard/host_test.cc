// Xem thu man Bang tin tren may tinh: g++ -I.. host_test.cc && ./a.out dash.bin out.ppm [mood] [city]
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "dashboard.h"
int main(int argc, char** argv) {
    FILE* f = fopen(argv[1], "rb");
    std::vector<uint8_t> blob(1 << 20);
    blob.resize(fread(blob.data(), 1, blob.size(), f));
    fclose(f);
    dash::Renderer R(blob.data(), blob.size());
    dash::Info in;
    in.time_ok = true; in.hh = 9; in.mm = 47; in.ss = 46; in.wday = 3; in.day = 2; in.month = 12; in.wifi = 3;
    in.weather_ok = true; in.is_day = true; in.icon = argc > 5 ? atoi(argv[5]) : 1; in.temp = 24; in.rain_pct = 40;
    strcpy(in.wdesc, "Ít mây");
    strcpy(in.city, argc > 4 ? argv[4] : "Hà Nội"); strcpy(in.city_short, argc > 6 ? argv[6] : "");
    in.lday = 24; in.lmonth = 10; in.tet_days = 66;
    in.mood = argc > 3 ? atoi(argv[3]) : 0; in.mood_pct = in.mood == 2 ? 25 : 85; in.bond = 3;
    const int W = getenv("W") ? atoi(getenv("W")) : 240, H = getenv("H") ? atoi(getenv("H")) : 240;
    std::vector<uint16_t> px(W * H);
    R.Render(px.data(), W, H, in);
    FILE* o = fopen(argv[2], "wb");
    fprintf(o, "P6 %d %d 255\n", W, H);
    for (uint16_t p : px) { uint8_t c[3] = {uint8_t((p >> 11) << 3), uint8_t(((p >> 5) & 63) << 2), uint8_t((p & 31) << 3)}; fwrite(c, 1, 3, o); }
    fclose(o);
}
