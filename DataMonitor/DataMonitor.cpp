#include "DataMonitor.h"

#include <algorithm>
#include <chrono>
#include <conio.h>   // _kbhit(), _getch() — Windows 전용
#include <ctime>
#include <iomanip>
#include <iostream>
#include <sstream>

// ─── ANSI 색상 코드 ──────────────────────────────────────────────────────────

namespace Clr {
    constexpr const char* Reset      = "\033[0m";
    constexpr const char* Dim        = "\033[2m";
    constexpr const char* Red        = "\033[31m";
    constexpr const char* Green      = "\033[32m";
    constexpr const char* Cyan       = "\033[36m";
    constexpr const char* BrRed      = "\033[91m";
    constexpr const char* BrGreen    = "\033[92m";
    constexpr const char* BrYellow   = "\033[93m";
    constexpr const char* BrBlue     = "\033[94m";
    constexpr const char* BrCyan     = "\033[96m";
    constexpr const char* BoldCyan   = "\033[1;36m";
    constexpr const char* BoldWhite  = "\033[1;37m";
    constexpr const char* BoldBlue   = "\033[1;34m";
    constexpr const char* BoldGreen  = "\033[1;32m";
}

// ─── 정적 헬퍼 함수 ──────────────────────────────────────────────────────────

void DataMonitor::clear_screen() {
    std::cout << "\033[2J\033[H" << std::flush;
}

void DataMonitor::hline(char ch, int w) {
    std::cout << std::string(w, ch) << '\n';
}

// UTF-8 문자열의 터미널 표시 너비 반환 (한글/CJK = 2칸, ASCII = 1칸)
static int utf8_width(const std::string& s) {
    int width = 0;
    for (size_t i = 0; i < s.size(); ) {
        unsigned char c = (unsigned char)s[i];
        if      (c < 0x80) { width += 1; i += 1; }
        else if (c < 0xE0) { width += 1; i += 2; }
        else if (c < 0xF0) { width += 2; i += 3; }  // 한글/CJK: 2칸
        else                { width += 2; i += 4; }
    }
    return width;
}

// 표시 너비 기준으로 w 칸에 맞게 자르기 (남은 칸은 공백으로 채움)
static std::string utf8_clip(const std::string& s, int w) {
    int cur = 0;
    for (size_t i = 0; i < s.size(); ) {
        unsigned char c = (unsigned char)s[i];
        size_t cb; int cw;
        if      (c < 0x80) { cb = 1; cw = 1; }
        else if (c < 0xE0) { cb = 2; cw = 1; }
        else if (c < 0xF0) { cb = 3; cw = 2; }
        else                { cb = 4; cw = 2; }
        if (cur + cw > w) return s.substr(0, i) + std::string(w - cur, ' ');
        cur += cw; i += cb;
    }
    return s;  // 이미 w 이하
}

std::string DataMonitor::rpad(const std::string& s, int w) {
    int dw = utf8_width(s);
    if (dw >= w) return utf8_clip(s, w);
    return s + std::string(w - dw, ' ');
}

std::string DataMonitor::lpad(const std::string& s, int w) {
    int dw = utf8_width(s);
    if (dw >= w) return utf8_clip(s, w);
    return std::string(w - dw, ' ') + s;
}

std::string DataMonitor::trunc(const std::string& s, int max_w) {
    if (utf8_width(s) <= max_w) return s;
    return utf8_clip(s, max_w - 1) + "~";
}

std::string DataMonitor::progress_bar(int pct, int bar_w) {
    pct = std::max(0, std::min(100, pct));
    int filled = (pct * bar_w) / 100;

    const char* color = (pct >= 75) ? Clr::BoldGreen
                      : (pct >= 40) ? Clr::BrYellow
                      : Clr::BrBlue;

    std::string bar = "[";
    bar += color;
    for (int i = 0; i < bar_w; ++i)
        bar += (i < filled) ? '#' : '.';
    bar += Clr::Reset;
    bar += "] ";

    std::ostringstream oss;
    oss << std::setw(3) << pct << '%';
    bar += oss.str();
    return bar;
}

std::string DataMonitor::colored_status(const std::string& s) {
    if (s == "pending")       return std::string(Clr::BrYellow) + s + Clr::Reset;
    if (s == "in_progress")   return std::string(Clr::BrBlue)   + s + Clr::Reset;
    if (s == "shipped")       return std::string(Clr::BrGreen)  + s + Clr::Reset;
    if (s == "cancelled")     return std::string(Clr::BrRed)    + s + Clr::Reset;
    if (s == "waiting")       return std::string(Clr::BrCyan)   + s + Clr::Reset;
    if (s == "in_production") return std::string(Clr::BoldBlue) + s + Clr::Reset;
    return s;
}

std::string DataMonitor::now_str() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf{};
    localtime_s(&tm_buf, &t);
    std::ostringstream oss;
    oss << std::put_time(&tm_buf, "%Y-%m-%d %H:%M:%S");
    return oss.str();
}

// ─── 생성자 / 소멸자 ─────────────────────────────────────────────────────────

DataMonitor::DataMonitor(fs::path data_dir, int refresh_sec)
    : data_dir_(std::move(data_dir)), refresh_sec_(refresh_sec) {}

DataMonitor::~DataMonitor() {
    running_ = false;
    refresh_cv_.notify_all();
    if (bg_thread_.joinable()) bg_thread_.join();
}

// ─── 백그라운드 갱신 스레드 ──────────────────────────────────────────────────

void DataMonitor::bg_refresh_loop() {
    while (running_) {
        {
            MonitorSnapshot snap = load_snapshot();
            std::lock_guard<std::mutex> lock(snapshot_mutex_);
            snapshot_ = std::move(snap);
        }
        data_ready_ = true;

        // 갱신 주기가 될 때까지 대기 (R 키 입력 시 즉시 깨어남)
        std::unique_lock<std::mutex> lock(refresh_cv_mutex_);
        refresh_cv_.wait_for(lock,
            std::chrono::seconds(refresh_sec_),
            [this] { return force_refresh_.load() || !running_.load(); });
        force_refresh_ = false;
    }
}

MonitorSnapshot DataMonitor::load_snapshot() const {
    MonitorSnapshot snap;
    snap.captured_at = now_str();
    try {
        InventoryManager  inv(data_dir_ / "inventory.json");
        OrderManager      ord(data_dir_ / "orders.json");
        ProductionManager prd(data_dir_ / "production.json");
        snap.inventory  = inv.get_all();
        snap.orders     = ord.get_all();
        snap.production = prd.get_all();
    } catch (const std::exception& e) {
        snap.has_error = true;
        snap.error_msg = e.what();
    }
    return snap;
}

// ─── 메인 루프 ───────────────────────────────────────────────────────────────

void DataMonitor::run() {
    bg_thread_ = std::thread(&DataMonitor::bg_refresh_loop, this);

    std::cout << "데이터 로딩 중..." << std::flush;
    while (!data_ready_ && running_)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

    MonitorSnapshot local_snap;
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        local_snap = snapshot_;
    }
    clear_screen();
    display(local_snap);

    while (running_) {
        // 백그라운드에서 새 데이터가 도착하면 화면 갱신
        if (data_ready_.exchange(false)) {
            {
                std::lock_guard<std::mutex> lock(snapshot_mutex_);
                local_snap = snapshot_;
            }
            clear_screen();
            display(local_snap);
        }

        // 논블로킹 키 입력 처리
        if (_kbhit()) {
            char c = _getch();
            handle_input(c);
            if (running_) {
                clear_screen();
                display(local_snap);
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    running_ = false;
    refresh_cv_.notify_all();
    if (bg_thread_.joinable()) bg_thread_.join();

    clear_screen();
    std::cout << "DataMonitor를 종료합니다.\n";
}

void DataMonitor::handle_input(char c) {
    switch (c) {
    case '1': current_view_ = View::Dashboard;  order_status_filter_ = ""; break;
    case '2': current_view_ = View::Inventory;  order_status_filter_ = ""; break;
    case '3': current_view_ = View::Orders;     order_status_filter_ = ""; break;
    case '4': current_view_ = View::Production; order_status_filter_ = ""; break;

    // 주문 상태 필터 (Orders 뷰 안에서만 의미 있음)
    case 'a': case 'A': order_status_filter_ = "pending";     current_view_ = View::Orders; break;
    case 'b': case 'B': order_status_filter_ = "in_progress"; current_view_ = View::Orders; break;
    case 'c': case 'C': order_status_filter_ = "shipped";     current_view_ = View::Orders; break;
    case 'd': case 'D': order_status_filter_ = "cancelled";   current_view_ = View::Orders; break;

    case 'r': case 'R':
        force_refresh_ = true;
        refresh_cv_.notify_one();
        // 백그라운드 스레드가 새 데이터를 올려놓을 시간을 짧게 대기
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        data_ready_.exchange(false);
        {
            std::lock_guard<std::mutex> lock(snapshot_mutex_);
        }
        data_ready_ = true;  // 다음 루프에서 화면 갱신 트리거
        break;

    case '+': refresh_sec_ = std::min(refresh_sec_ + 1, 60); break;
    case '-': refresh_sec_ = std::max(refresh_sec_ - 1, 1);  break;
    case 'q': case 'Q': running_ = false; break;
    }
}

// ─── 화면 표시 ───────────────────────────────────────────────────────────────

static constexpr int W = 80;  // 표준 터미널 너비

void DataMonitor::display(const MonitorSnapshot& snap) const {
    show_header(snap);
    show_nav();

    if (snap.has_error) {
        std::cout << Clr::BrRed
                  << "  [오류] 데이터 읽기 실패: " << snap.error_msg
                  << Clr::Reset << "\n";
        show_footer();
        return;
    }

    switch (current_view_) {
    case View::Dashboard:   show_dashboard(snap);   break;
    case View::Inventory:   show_inventory(snap);   break;
    case View::Orders:      show_orders(snap);      break;
    case View::Production:  show_production(snap);  break;
    }

    show_footer();
}

void DataMonitor::show_header(const MonitorSnapshot& snap) const {
    std::cout << Clr::BoldCyan;
    hline('=', W);

    // 첫 번째 줄: 제목 + 타임스탬프
    std::string title = "  반도체 공정 데이터 관리자 모니터";
    std::string ts    = "[" + snap.captured_at + "]";
    int gap1 = W - (int)title.size() - (int)ts.size();
    std::cout << title << std::string(std::max(1, gap1), ' ') << ts << "\n";

    // 두 번째 줄: 데이터 경로 + 갱신 주기
    std::string path_s     = "  데이터 경로: " + data_dir_.string();
    std::string interval_s = "갱신: " + std::to_string(refresh_sec_) + "초";
    int gap2 = W - (int)path_s.size() - (int)interval_s.size();
    if ((int)path_s.size() > W - 12)
        path_s = "  " + trunc(data_dir_.string(), W - 16) + "  ";
    std::cout << path_s << std::string(std::max(1, gap2), ' ') << interval_s << "\n";

    hline('=', W);
    std::cout << Clr::Reset;
}

void DataMonitor::show_nav() const {
    std::cout << "\n"
              << Clr::BoldWhite
              << " [1] 대시보드  [2] 재고 현황  [3] 주문 목록  [4] 생산 현황"
              << "  [R] 새로고침  [+/-] 갱신주기  [Q] 종료"
              << Clr::Reset << "\n";

    if (current_view_ == View::Orders) {
        std::cout << Clr::Dim
                  << "   주문 필터: [A] pending  [B] in_progress  [C] shipped  "
                     "[D] cancelled  [3] 전체"
                  << Clr::Reset << "\n";
    }
    std::cout << "\n";
}

void DataMonitor::show_dashboard(const MonitorSnapshot& snap) const {
    // ── 요약 통계 계산 ───────────────────────────────────────────────────────
    int total_stock = 0;
    for (const auto& item : snap.inventory)
        total_stock += item.current_stock.quantity;

    int pending = 0, in_prog = 0, shipped = 0, cancelled = 0;
    for (const auto& o : snap.orders) {
        if      (o.status == "pending")     ++pending;
        else if (o.status == "in_progress") ++in_prog;
        else if (o.status == "shipped")     ++shipped;
        else if (o.status == "cancelled")   ++cancelled;
    }

    int waiting = 0, in_prod = 0, total_pct = 0;
    for (const auto& p : snap.production) {
        if      (p.status == "waiting")       ++waiting;
        else if (p.status == "in_production") { ++in_prod; total_pct += p.progress_pct; }
    }

    // ── 요약 박스 ────────────────────────────────────────────────────────────
    std::cout << Clr::BoldWhite << "[ 통합 현황 요약 ]" << Clr::Reset << "\n";
    hline('-', W);
    std::cout << "  " << Clr::Cyan << "재고 품목: "
              << Clr::BoldWhite << snap.inventory.size() << "종"
              << Clr::Cyan      << "   총 재고량: "
              << Clr::BoldWhite << total_stock << " EA"
              << Clr::Reset     << "\n";
    std::cout << "  주문 —  "
              << Clr::BrYellow << "대기: "      << pending   << "건  "
              << Clr::BrBlue   << "진행 중: "   << in_prog   << "건  "
              << Clr::BrGreen  << "출하 완료: " << shipped   << "건  "
              << Clr::Dim      << "취소: "       << cancelled << "건"
              << Clr::Reset    << "   (합계: " << snap.orders.size() << "건)\n";
    std::cout << "  생산 —  "
              << Clr::BrCyan  << "대기: "    << waiting << "건  "
              << Clr::BoldBlue << "생산 중: " << in_prod  << "건";
    if (in_prod > 0) {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(1) << (double)total_pct / in_prod;
        std::cout << Clr::Dim << " (평균 진행률: " << oss.str() << "%)";
    }
    std::cout << Clr::Reset << "   (합계: " << snap.production.size() << "건)\n";
    hline('-', W);

    // ── 재고 현황 미니 테이블 ────────────────────────────────────────────────
    std::cout << "\n" << Clr::BoldCyan
              << "[ 재고 현황  " << snap.inventory.size() << "종 ]"
              << Clr::Reset << "\n";
    hline('-', W);
    //   ID(8)  Name(22)  Qty(6)  Unit(4)  Yield(6)  Updated(16) = 8+2+22+2+6+2+4+2+6+2+16 = 72 (W=80)
    std::cout << Clr::BoldWhite
              << "  " << rpad("샘플 ID", 8) << "  "
              << rpad("샘플명", 22)         << "  "
              << lpad("수량", 6)            << "  "
              << rpad("단위", 4)            << "  "
              << lpad("수율", 6)            << "  "
              << "갱신 시각"
              << Clr::Reset << "\n";
    hline('-', W);
    if (snap.inventory.empty()) {
        std::cout << Clr::Dim << "  (재고 데이터 없음)\n" << Clr::Reset;
    } else {
        for (const auto& item : snap.inventory) {
            int qty = item.current_stock.quantity;
            const char* qty_color = (qty < 10)  ? Clr::BrRed
                                  : (qty < 50)  ? Clr::BrYellow
                                  : Clr::BrGreen;
            std::ostringstream yield_s;
            yield_s << std::fixed << std::setprecision(1)
                    << (item.yield_rate * 100.0) << "%";

            std::cout << "  " << rpad(trunc(item.sample_id, 8), 8) << "  "
                      << rpad(trunc(item.sample_name, 22), 22)     << "  "
                      << qty_color
                      << lpad(std::to_string(qty), 6)
                      << Clr::Reset << "  "
                      << rpad(item.current_stock.unit, 4)          << "  "
                      << lpad(yield_s.str(), 6)                    << "  "
                      << trunc(item.current_stock.last_updated, 19)
                      << "\n";
        }
    }
    hline('-', W);

    // ── 주문 미니 테이블 ─────────────────────────────────────────────────────
    if (!snap.orders.empty()) {
        std::cout << "\n" << Clr::BoldCyan
                  << "[ 주문 목록  " << snap.orders.size() << "건 ]"
                  << Clr::Reset << "\n";
        hline('-', W);
        //  OrderNum(20)  Sample(16)  Qty(5)  Company(15)  Status
        std::cout << Clr::BoldWhite
                  << "  " << rpad("주문번호", 20) << "  "
                  << rpad("샘플명", 16)            << "  "
                  << lpad("수량", 5)               << "  "
                  << rpad("고객사", 15)             << "  "
                  << "상태"
                  << Clr::Reset << "\n";
        hline('-', W);
        for (const auto& o : snap.orders) {
            std::cout << "  " << rpad(trunc(o.order_number, 20), 20) << "  "
                      << rpad(trunc(o.sample_name, 16), 16)          << "  "
                      << lpad(std::to_string(o.order_quantity), 5)   << "  "
                      << rpad(trunc(o.customer.company_name, 15), 15) << "  "
                      << colored_status(o.status)
                      << "\n";
        }
        hline('-', W);
    }

    // ── 생산 미니 테이블 ─────────────────────────────────────────────────────
    if (!snap.production.empty()) {
        std::cout << "\n" << Clr::BoldCyan
                  << "[ 생산 현황  " << snap.production.size() << "건 ]"
                  << Clr::Reset << "\n";
        hline('-', W);
        //  ProdID(20)  Sample(16)  Status(14+pad)  Progress
        std::cout << Clr::BoldWhite
                  << "  " << rpad("생산 ID", 20) << "  "
                  << rpad("샘플명", 16)           << "  "
                  << rpad("상태", 14)              << "  "
                  << "진행률"
                  << Clr::Reset << "\n";
        hline('-', W);
        for (const auto& p : snap.production) {
            // 상태 텍스트를 먼저 패딩 후 색상 적용
            int pad = std::max(0, 14 - (int)p.status.size());
            std::cout << "  " << rpad(trunc(p.production_id, 20), 20) << "  "
                      << rpad(trunc(p.sample_name, 16), 16)           << "  "
                      << colored_status(p.status) << std::string(pad, ' ') << "  "
                      << progress_bar(p.progress_pct, 18)
                      << "\n";
        }
        hline('-', W);
    }
}

void DataMonitor::show_inventory(const MonitorSnapshot& snap) const {
    std::cout << Clr::BoldCyan
              << "[ 재고 현황 상세  " << snap.inventory.size() << "종 ]"
              << Clr::Reset << "\n";
    hline('=', W);
    //  ID(8)  Name(22)  Qty(6)  Unit(4)  Yield(6)  AvgTime(10)  Updated(19)
    std::cout << Clr::BoldWhite
              << "  " << rpad("샘플 ID", 8)         << "  "
              << rpad("샘플명", 22)                  << "  "
              << lpad("수량", 6)                     << "  "
              << rpad("단위", 4)                     << "  "
              << lpad("수율", 6)                     << "  "
              << "갱신 시각"
              << Clr::Reset << "\n";
    hline('-', W);

    if (snap.inventory.empty()) {
        std::cout << Clr::Dim << "  (재고 데이터 없음)\n" << Clr::Reset;
    } else {
        for (const auto& item : snap.inventory) {
            int qty = item.current_stock.quantity;
            const char* qty_color = (qty < 10)  ? Clr::BrRed
                                  : (qty < 50)  ? Clr::BrYellow
                                  : Clr::BrGreen;
            std::ostringstream yield_s;
            yield_s << std::fixed << std::setprecision(1)
                    << (item.yield_rate * 100.0) << "%";

            std::cout << "  " << rpad(trunc(item.sample_id, 8), 8) << "  "
                      << rpad(trunc(item.sample_name, 22), 22)     << "  "
                      << qty_color
                      << lpad(std::to_string(qty), 6)
                      << Clr::Reset << "  "
                      << rpad(item.current_stock.unit, 4)          << "  "
                      << lpad(yield_s.str(), 6)                    << "  "
                      << trunc(item.current_stock.last_updated, 19)
                      << "\n";
        }
    }
    hline('=', W);

    // 평균 생산 시간 및 수율 상세
    if (!snap.inventory.empty()) {
        std::cout << "\n" << Clr::BoldWhite << "[ 생산 파라미터 ]" << Clr::Reset << "\n";
        hline('-', W);
        std::cout << Clr::BoldWhite
                  << "  " << rpad("샘플 ID", 8) << "  "
                  << rpad("샘플명", 22)          << "  "
                  << lpad("평균 생산(h)", 12)    << "  "
                  << lpad("수율(%)", 8)
                  << Clr::Reset << "\n";
        hline('-', W);
        for (const auto& item : snap.inventory) {
            std::ostringstream time_s, yield_s;
            time_s  << std::fixed << std::setprecision(1) << item.avg_production_time_hours;
            yield_s << std::fixed << std::setprecision(2) << (item.yield_rate * 100.0);

            const char* yield_color = (item.yield_rate >= 0.95) ? Clr::BrGreen
                                    : (item.yield_rate >= 0.85) ? Clr::BrYellow
                                    : Clr::BrRed;
            std::cout << "  " << rpad(trunc(item.sample_id, 8), 8) << "  "
                      << rpad(trunc(item.sample_name, 22), 22)     << "  "
                      << lpad(time_s.str() + " h", 12)             << "  "
                      << yield_color << lpad(yield_s.str() + "%", 8) << Clr::Reset
                      << "\n";
        }
        hline('-', W);
    }
}

void DataMonitor::show_orders(const MonitorSnapshot& snap) const {
    // 상태 필터 적용
    std::vector<Order> filtered;
    for (const auto& o : snap.orders) {
        if (order_status_filter_.empty() || o.status == order_status_filter_)
            filtered.push_back(o);
    }

    std::string title = "[ 주문 목록";
    if (!order_status_filter_.empty())
        title += "  필터: " + order_status_filter_;
    title += "  " + std::to_string(filtered.size()) + "건 ]";

    std::cout << Clr::BoldCyan << title << Clr::Reset << "\n";
    hline('=', W);
    //  OrderNum(20)  Sample(16)  Qty(5)  Company(15)  Status
    std::cout << Clr::BoldWhite
              << "  " << rpad("주문번호", 20) << "  "
              << rpad("샘플명", 16)            << "  "
              << lpad("수량", 5)               << "  "
              << rpad("고객사", 15)             << "  "
              << "상태"
              << Clr::Reset << "\n";
    hline('-', W);

    if (filtered.empty()) {
        std::cout << Clr::Dim << "  (해당 조건의 주문 없음)\n" << Clr::Reset;
    } else {
        for (const auto& o : filtered) {
            std::cout << "  " << rpad(trunc(o.order_number, 20), 20) << "  "
                      << rpad(trunc(o.sample_name, 16), 16)          << "  "
                      << lpad(std::to_string(o.order_quantity), 5)   << "  "
                      << rpad(trunc(o.customer.company_name, 15), 15) << "  "
                      << colored_status(o.status)
                      << "\n";
        }
    }
    hline('=', W);

    // 고객 정보 상세
    if (!filtered.empty()) {
        std::cout << "\n" << Clr::BoldWhite << "[ 고객 연락처 ]" << Clr::Reset << "\n";
        hline('-', W);
        std::cout << Clr::BoldWhite
                  << "  " << rpad("주문번호", 20) << "  "
                  << rpad("담당자", 12)            << "  "
                  << rpad("이메일", 24)            << "  "
                  << "전화번호"
                  << Clr::Reset << "\n";
        hline('-', W);
        for (const auto& o : filtered) {
            std::cout << "  " << rpad(trunc(o.order_number, 20), 20)         << "  "
                      << rpad(trunc(o.customer.contact_person, 12), 12)      << "  "
                      << rpad(trunc(o.customer.contact_email, 24), 24)       << "  "
                      << o.customer.contact_phone
                      << "\n";
        }
        hline('-', W);
    }

    // 주문 날짜 + 상태 이력
    if (!filtered.empty()) {
        std::cout << "\n" << Clr::BoldWhite << "[ 주문 일자 ]" << Clr::Reset << "\n";
        hline('-', W);
        std::cout << Clr::BoldWhite
                  << "  " << rpad("주문번호", 20) << "  "
                  << rpad("주문 일시", 20)         << "  "
                  << "현재 상태"
                  << Clr::Reset << "\n";
        hline('-', W);
        for (const auto& o : filtered) {
            std::cout << "  " << rpad(trunc(o.order_number, 20), 20) << "  "
                      << rpad(trunc(o.order_date, 20), 20)            << "  "
                      << colored_status(o.status)
                      << "\n";
        }
        hline('-', W);
    }
}

void DataMonitor::show_production(const MonitorSnapshot& snap) const {
    std::cout << Clr::BoldCyan
              << "[ 생산 현황  " << snap.production.size() << "건 ]"
              << Clr::Reset << "\n";
    hline('=', W);

    if (snap.production.empty()) {
        std::cout << Clr::Dim << "  (생산 큐 비어 있음)\n" << Clr::Reset;
        hline('=', W);
        return;
    }

    // 생산 항목 목록
    //  ProdID(20)  Sample(16)  OrderNum(20)  Status
    std::cout << Clr::BoldWhite
              << "  " << rpad("생산 ID", 20) << "  "
              << rpad("샘플명", 16)           << "  "
              << rpad("연결 주문번호", 20)    << "  "
              << "상태"
              << Clr::Reset << "\n";
    hline('-', W);
    for (const auto& p : snap.production) {
        std::cout << "  " << rpad(trunc(p.production_id, 20), 20) << "  "
                  << rpad(trunc(p.sample_name, 16), 16)            << "  "
                  << rpad(trunc(p.order_number, 20), 20)            << "  "
                  << colored_status(p.status)
                  << "\n";
    }
    hline('=', W);

    // 진행률 상세
    std::cout << "\n" << Clr::BoldWhite << "[ 생산 진행률 상세 ]" << Clr::Reset << "\n";
    hline('-', W);
    //  ProdID(20)  PlanQty(8)  StartedAt(20)  Progress
    std::cout << Clr::BoldWhite
              << "  " << rpad("생산 ID", 20)  << "  "
              << lpad("계획 수량", 9)          << "  "
              << rpad("시작 시각", 20)         << "  "
              << "진행률"
              << Clr::Reset << "\n";
    hline('-', W);
    for (const auto& p : snap.production) {
        std::string started = p.started_at.empty() ? "-" : trunc(p.started_at, 19);
        std::cout << "  " << rpad(trunc(p.production_id, 20), 20) << "  "
                  << lpad(std::to_string(p.planned_quantity) + " EA", 9) << "  "
                  << rpad(started, 20)                             << "  "
                  << progress_bar(p.progress_pct, 22)
                  << "\n";
    }

    // 예상 완료 시각
    bool has_est = false;
    for (const auto& p : snap.production)
        if (!p.estimated_completion.empty()) { has_est = true; break; }

    if (has_est) {
        std::cout << "\n" << Clr::BoldWhite << "[ 예상 완료 시각 ]" << Clr::Reset << "\n";
        hline('-', W);
        for (const auto& p : snap.production) {
            if (p.estimated_completion.empty()) continue;
            std::cout << "  " << rpad(trunc(p.production_id, 20), 20) << "  "
                      << "예상 완료: " << p.estimated_completion
                      << "\n";
        }
        hline('-', W);
    } else {
        hline('=', W);
    }
}

void DataMonitor::show_footer() const {
    std::cout << "\n"
              << Clr::Dim
              << "  자동 갱신: " << refresh_sec_
              << "초  |  [1-4] 뷰 전환  [A-D] 주문 필터  [R] 즉시 갱신  [+/-] 간격  [Q] 종료"
              << Clr::Reset << "\n";
}
