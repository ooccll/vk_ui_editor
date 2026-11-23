#include "editor_runtime.h"
#include "collider_sprite_contour.h"

int main(int argc, char** argv) {
    inspector::readColliderContour = inspector::readSpriteColliderContour;
    return editor::runApplication(argc, argv);
}
