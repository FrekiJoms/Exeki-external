#include <Windows.h>

#include <cstdio>
#include <string>

#include "json.h"
#include "pe.h"

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::fputs("usage: exeki-injection-test <exeki-payload.dll>\n", stderr);
        return 2;
    }

    exeki::pe::Image image;
    std::string error;
    if (!exeki::pe::load(argv[1], image, error)) {
        std::fprintf(stderr, "payload load failed: %s\n", error.c_str());
        return 1;
    }
    if (image.preferred_base == 0 || image.size_of_image == 0) {
        std::fputs("payload image has no preferred base or size\n", stderr);
        return 1;
    }
    if (exeki::pe::export_rva(image, "ExekiBootstrap") == 0 || exeki::pe::export_rva(image, "ExekiStart") == 0) {
        std::fputs("payload exports are missing\n", stderr);
        return 1;
    }
    if (image.tls.present && image.tls.index_rva == 0) {
        std::fputs("payload has a TLS directory but no index RVA\n", stderr);
        return 1;
    }
    if (image.import_rva == 0) {
        std::fputs("payload has no import directory\n", stderr);
        return 1;
    }

    std::map<std::string, exeki::json::Value> values;
    if (!exeki::json::parse_object(R"({"a":1,"b":"two"})", values, error) || values["a"].number != 1 ||
        values["b"].string != "two") {
        std::fprintf(stderr, "json self-test failed: %s\n", error.c_str());
        return 1;
    }

    std::printf("OK image=%llu exports=%u imports=%u tls=%d\n",
                static_cast<unsigned long long>(image.size_of_image),
                exeki::pe::export_rva(image, "ExekiStart"),
                image.import_size,
                image.tls.present ? 1 : 0);
    return 0;
}
