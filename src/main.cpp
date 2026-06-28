#include "VoxelWorld/Graphics.h"

int main()
{
    voxel::logStartupCheckpoint("main entered");
    voxel::logStartupCheckpoint("application construction begin");
    voxel::Application app;
    voxel::logStartupCheckpoint("application constructed");
    return app.run();
}
