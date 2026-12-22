#include "engine/core/ServiceLocator.h"

namespace se {

ServiceLocator& ServiceLocator::Get() {
    static ServiceLocator instance;
    return instance;
}

}  // namespace se
