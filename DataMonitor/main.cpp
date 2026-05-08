#include <filesystem>
#include <iostream>
#include <string>
#include <windows.h>

#include "DataMonitor.h"

namespace fs = std::filesystem;

// 존재하는 데이터 디렉토리를 여러 후보 경로에서 탐색
static fs::path find_data_dir(const char* exe_path) {
    fs::path exe_dir = fs::path(exe_path).parent_path();

    // inventory.json 이 있는 첫 번째 경로를 반환
    // 실행 파일 위치 예: DataMonitor/DataMonitor/x64/Debug/
    // 4단계 위 = 솔루션 상위(semi/) 디렉토리
    const fs::path candidates[] = {
        exe_dir / "data",
        fs::current_path() / "data",
        // x64\Debug 빌드 출력 위치에서 4단계 위 = 솔루션 상위 디렉토리
        exe_dir / ".." / ".." / ".." / ".." / "DataPersistence" / "x64" / "Debug" / "data",
        exe_dir / ".." / ".." / ".." / ".." / "DataPersistence" / "DataPersistence" / "x64" / "Debug" / "data",
        exe_dir / ".." / ".." / ".." / ".." / "DataPersistence" / "DataPersistence" / "data",
        exe_dir / ".." / ".." / ".." / ".." / "DataPersistence" / "data",
        // 2단계 위 (다른 빌드 구조 대응)
        exe_dir / ".." / ".." / "DataPersistence" / "x64" / "Debug" / "data",
        exe_dir / ".." / ".." / "DataPersistence" / "DataPersistence" / "data",
        exe_dir / ".." / ".." / "DataPersistence" / "data",
    };

    for (const auto& p : candidates) {
        std::error_code ec;
        fs::path resolved = fs::weakly_canonical(p, ec);
        if (!ec && fs::exists(resolved / "inventory.json"))
            return resolved;
    }
    return {};
}

int main(int argc, char* argv[]) {
    // ANSI 이스케이프 코드 및 UTF-8 활성화 (Windows)
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD dwMode = 0;
    if (GetConsoleMode(hOut, &dwMode))
        SetConsoleMode(hOut, dwMode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    fs::path data_dir;

    if (argc >= 2) {
        // 명령줄 인수로 경로 지정
        data_dir = fs::path(argv[1]);
        if (!fs::exists(data_dir)) {
            std::cerr << "오류: 지정한 경로가 존재하지 않습니다: " << argv[1] << "\n";
            return 1;
        }
    } else {
        // 자동 탐색
        data_dir = find_data_dir(argv[0]);
        if (data_dir.empty()) {
            std::cerr << "오류: 데이터 디렉토리를 찾을 수 없습니다.\n"
                      << "사용법: DataMonitor.exe [데이터_경로]\n"
                      << "예시:   DataMonitor.exe ..\\..\\DataPersistence\\x64\\Debug\\data\n";
            return 1;
        }
    }

    try {
        DataMonitor monitor(data_dir);
        monitor.run();
    } catch (const std::exception& e) {
        std::cerr << "치명적 오류: " << e.what() << "\n";
        return 1;
    }

    return 0;
}
