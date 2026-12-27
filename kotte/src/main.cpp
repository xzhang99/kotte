#include "kotte/application.hpp"
#include "kotte/config.hpp"
#include "kotte/ldtk.hpp"
#include "kotte/level.hpp"

#include <exception>
#include <utility>

int main([[maybe_unused]] int argc, [[maybe_unused]] char** argv)
{
    try
    {
        const kotte::Config config =
            kotte::load_config("config/config.json", "config/config_schema.json");
        const kotte::LdtkProject project{ "assets/levels/kotte.ldtk" };
        kotte::Level level = kotte::load_level(project, 0);

        kotte::Application app{ 1280, 720, "Kotte", config, std::move(level) };
        app.run();
    }
    catch (const std::exception& error)
    {
        TraceLog(LOG_ERROR, "%s", error.what());
        return 1;
    }
    return 0;
}
