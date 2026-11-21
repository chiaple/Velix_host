// 测试用的假烧录工具：打印收到的参数、要烧的文件多大，再打印几行进度；退出码取环境变量 FAKE_PROGRAMMER_EXIT
#include <cstdio>
#include <cstdlib>

int main(int argc, char **argv)
{
    long size = -1;
    for (int i = 1; i < argc; ++i) {
        std::printf("arg %s\n", argv[i]);
        if (std::FILE *f = std::fopen(argv[i], "rb")) {
            std::fseek(f, 0, SEEK_END);
            size = std::ftell(f);
            std::fclose(f);
        }
    }
    std::printf("size=%ld\n", size);
    std::printf("Download  [=====    ]  50%%\r");
    std::printf("Download  [=========] 100%%\n");
    std::fflush(stdout);
    const char *code = std::getenv("FAKE_PROGRAMMER_EXIT");
    if (code && std::atoi(code) != 0)
        std::printf("Error: target not found\n");
    return code ? std::atoi(code) : 0;
}
