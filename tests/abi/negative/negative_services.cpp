// Must not compile: tide_services has no Qt6::Gui on its link interface, so image decoding
// stays in tide_ui behind IIconDecoder (01 §2, D-004).
#include <QImage>

int main() {
    return 0;
}
