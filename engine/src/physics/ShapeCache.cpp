#include "engine/physics/ShapeCache.h"

namespace se {

ShapeCache& ShapeCache::Instance() {
    static ShapeCache instance;
    return instance;
}

}  // namespace se
