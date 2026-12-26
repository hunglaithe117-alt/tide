// Catch2 entry point that owns the process-wide QCoreApplication. Qt networking and queued signals
// need one, and Qt allows only one per process.
#include <catch2/catch_session.hpp>

#include <QCoreApplication>

int main(int argc, char* argv[]) {
    QCoreApplication application(argc, argv);
    return Catch::Session().run(argc, argv);
}
