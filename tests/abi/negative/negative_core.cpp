// Must not compile: tide_core has no Qt6::Gui on its link interface (01 §2, D-004).
#include <QImage>

int main() {
    return 0;
}
