// Must not compile: tide_services does not link Qt6::Gui; image decoding stays in tide_ui
// behind IIconDecoder.
#include <QImage>

int main() {
    return 0;
}
