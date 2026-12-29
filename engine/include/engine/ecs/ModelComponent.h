#pragma once

#include <memory>
#include <string>

namespace se {

class Model;

struct ModelComponent {
    std::shared_ptr<Model> model;
    std::string File;  // what the model came from, for scene files (ComponentRegistry)
    bool IsVisible = true;
    bool CastShadows = true;
    bool ReceiveShadows = true;
    
    ModelComponent() = default;
    ModelComponent(const ModelComponent&) = default;
    ModelComponent(std::shared_ptr<Model> m) : model(std::move(m)) {}
};

}  // namespace se
