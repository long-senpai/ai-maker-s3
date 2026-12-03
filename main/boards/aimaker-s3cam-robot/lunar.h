// Lich am Viet Nam (mui gio +7), thuat toan cua Ho Ngoc Duc (thien van, khong can bang tra).
// Khong phu thuoc ESP-IDF: dich duoc tren may tinh de kiem tra.
#pragma once

#include <cmath>

namespace lunar {

struct Date {
    int day = 0, month = 0, year = 0;
    bool leap = false;   // thang nhuan
};

namespace detail {
constexpr double kPi = 3.14159265358979323846;
constexpr double kTz = 7.0;

inline long Int(double d) { return long(std::floor(d)); }

inline long JdFromDate(int dd, int mm, int yy) {
    long a = (14 - mm) / 12;
    long y = yy + 4800 - a;
    long m = mm + 12 * a - 3;
    return dd + (153 * m + 2) / 5 + 365 * y + y / 4 - y / 100 + y / 400 - 32045;
}

inline void JdToDate(long jd, int* dd, int* mm, int* yy) {
    long a = jd + 32044;
    long b = (4 * a + 3) / 146097;
    long c = a - b * 146097 / 4;
    long d = (4 * c + 3) / 1461;
    long e = c - 1461 * d / 4;
    long m = (5 * e + 2) / 153;
    *dd = int(e - (153 * m + 2) / 5 + 1);
    *mm = int(m + 3 - 12 * (m / 10));
    *yy = int(b * 100 + d - 4800 + m / 10);
}

inline double NewMoon(long k) {
    const double T = k / 1236.85, T2 = T * T, T3 = T2 * T, dr = kPi / 180;
    double jd1 = 2415020.75933 + 29.53058868 * k + 0.0001178 * T2 - 0.000000155 * T3;
    jd1 += 0.00033 * std::sin((166.56 + 132.87 * T - 0.009173 * T2) * dr);
    const double M = 359.2242 + 29.10535608 * k - 0.0000333 * T2 - 0.00000347 * T3;
    const double Mpr = 306.0253 + 385.81691806 * k + 0.0107306 * T2 + 0.00001236 * T3;
    const double F = 21.2964 + 390.67050646 * k - 0.0016528 * T2 - 0.00000239 * T3;
    double c1 = (0.1734 - 0.000393 * T) * std::sin(M * dr) + 0.0021 * std::sin(2 * dr * M);
    c1 = c1 - 0.4068 * std::sin(Mpr * dr) + 0.0161 * std::sin(dr * 2 * Mpr);
    c1 = c1 - 0.0004 * std::sin(dr * 3 * Mpr);
    c1 = c1 + 0.0104 * std::sin(dr * 2 * F) - 0.0051 * std::sin(dr * (M + Mpr));
    c1 = c1 - 0.0074 * std::sin(dr * (M - Mpr)) + 0.0004 * std::sin(dr * (2 * F + M));
    c1 = c1 - 0.0004 * std::sin(dr * (2 * F - M)) - 0.0006 * std::sin(dr * (2 * F + Mpr));
    c1 = c1 + 0.0010 * std::sin(dr * (2 * F - Mpr)) + 0.0005 * std::sin(dr * (2 * Mpr + M));
    double deltat;
    if (T < -11) deltat = 0.001 + 0.000839 * T + 0.0002261 * T2 - 0.00000845 * T3 - 0.000000081 * T * T3;
    else deltat = -0.000278 + 0.000265 * T + 0.000262 * T2;
    return jd1 + c1 - deltat;
}

inline double SunLongitude(double jdn) {
    const double T = (jdn - 2451545.0) / 36525, T2 = T * T, dr = kPi / 180;
    const double M = 357.52910 + 35999.05030 * T - 0.0001559 * T2 - 0.00000048 * T * T2;
    const double L0 = 280.46645 + 36000.76983 * T + 0.0003032 * T2;
    double DL = (1.914600 - 0.004817 * T - 0.000014 * T2) * std::sin(dr * M);
    DL += (0.019993 - 0.000101 * T) * std::sin(dr * 2 * M) + 0.000290 * std::sin(dr * 3 * M);
    double L = (L0 + DL) * dr;
    return L - kPi * 2 * Int(L / (kPi * 2));
}

inline long NewMoonDay(long k) { return Int(NewMoon(k) + 0.5 + kTz / 24); }
inline long SunLong(long day) { return Int(SunLongitude(day - 0.5 - kTz / 24) / kPi * 6); }

inline long LunarMonth11(int yy) {
    long off = JdFromDate(31, 12, yy) - 2415021;
    long k = Int(off / 29.530588853);
    long nm = NewMoonDay(k);
    if (SunLong(nm) >= 9) nm = NewMoonDay(k - 1);
    return nm;
}

inline int LeapMonthOffset(long a11) {
    long k = Int((a11 - 2415021.076998695) / 29.530588853 + 0.5);
    long last;
    int i = 1;
    long arc = SunLong(NewMoonDay(k + i));
    do {
        last = arc;
        i++;
        arc = SunLong(NewMoonDay(k + i));
    } while (arc != last && i < 14);
    return i - 1;
}
}  // namespace detail

inline long JulianDay(int dd, int mm, int yy) { return detail::JdFromDate(dd, mm, yy); }

// Duong lich -> am lich
inline Date FromSolar(int dd, int mm, int yy) {
    using namespace detail;
    long day = JdFromDate(dd, mm, yy);
    long k = Int((day - 2415021.076998695) / 29.530588853);
    long month_start = NewMoonDay(k + 1);
    if (month_start > day) month_start = NewMoonDay(k);
    long a11 = LunarMonth11(yy), b11 = a11;
    Date r;
    if (a11 >= month_start) {
        r.year = yy;
        a11 = LunarMonth11(yy - 1);
    } else {
        r.year = yy + 1;
        b11 = LunarMonth11(yy + 1);
    }
    r.day = int(day - month_start + 1);
    long diff = Int((month_start - a11) / 29.0);
    r.month = int(diff + 11);
    if (b11 - a11 > 365) {
        long leap_diff = LeapMonthOffset(a11);
        if (diff >= leap_diff) {
            r.month = int(diff + 10);
            if (diff == leap_diff) r.leap = true;
        }
    }
    if (r.month > 12) r.month -= 12;
    if (r.month >= 11 && diff < 4) r.year -= 1;
    return r;
}

// Am lich -> so ngay Julius (duong lich); -1 neu thang nhuan khong ton tai
inline long ToJulian(int lday, int lmonth, int lyear, bool leap = false) {
    using namespace detail;
    long a11, b11;
    if (lmonth < 11) {
        a11 = LunarMonth11(lyear - 1);
        b11 = LunarMonth11(lyear);
    } else {
        a11 = LunarMonth11(lyear);
        b11 = LunarMonth11(lyear + 1);
    }
    long k = Int(0.5 + (a11 - 2415021.076998695) / 29.530588853);
    long off = lmonth - 11;
    if (off < 0) off += 12;
    if (b11 - a11 > 365) {
        long leap_off = LeapMonthOffset(a11);
        long leap_month = leap_off - 2;
        if (leap_month < 0) leap_month += 12;
        if (leap && lmonth != leap_month) return -1;
        if (leap || off >= leap_off) off += 1;
    }
    return NewMoonDay(k + off) + lday - 1;
}

// So ngay tu hom nay (duong lich) den mung 1 Tet sap toi; 0 = hom nay la mung 1
inline int DaysToTet(int dd, int mm, int yy) {
    Date l = FromSolar(dd, mm, yy);
    long today = JulianDay(dd, mm, yy);
    long tet = ToJulian(1, 1, l.year + 1);
    if (l.month == 1 && l.day == 1 && !l.leap) return 0;
    return int(tet - today);
}

inline const char* CanOf(int lyear) {
    static const char* can[] = {"Canh", "Tân", "Nhâm", "Quý", "Giáp", "Ất", "Bính", "Đinh", "Mậu", "Kỷ"};
    return can[((lyear % 10) + 10) % 10];
}
inline const char* ChiOf(int lyear) {
    static const char* chi[] = {"Thân", "Dậu", "Tuất", "Hợi", "Tý", "Sửu", "Dần", "Mão", "Thìn", "Tỵ", "Ngọ", "Mùi"};
    return chi[((lyear % 12) + 12) % 12];
}

}  // namespace lunar
