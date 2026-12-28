#pragma once
/**
 * HubLayer.h - the hub's window: the projects, and the page that makes a new one.
 */
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "ProjectList.h"
#include "Templates.h"
#include "Update.h"
#include "engine/Layer.h"
#include "engine/core/Project.h"
#include "engine/renderer/Texture.h"
#include "ui/Guide.h"

namespace mst {

class HubLayer : public se::Layer {
   public:
    HubLayer() : Layer("Hub") {}

    void OnAttach() override;
    void OnUpdate(float dt) override;
    void OnRender() override;
    void OnImGuiRender() override;

   private:
    struct Row {
        KnownProject                 known;
        se::ProjectInfo              info;
        std::string                  folder, opened, problem;
        std::shared_ptr<se::Texture> picture;
    };

    void Reload();
    void Header();
    void Projects();
    void UpdateMenu();
    void UpdateNotice();
    void ProjectRow(size_t index);
    void NewProject();
    void TemplateCard(size_t index);
    void Created();

    void Open(const std::filesystem::path& folder);
    void OpenFolder();
    void Locate(const std::filesystem::path& lost);
    void Create();
    void KeepUpdating();

    ProjectList                               list_;
    std::vector<Row>                          rows_;
    std::vector<Template>                     templates_;
    std::vector<std::shared_ptr<se::Texture>> previews_;
    std::shared_ptr<se::Texture>              logo_;
    std::string                               search_, message_;
    bool                                      failed_ = false;  // the message is an error
    double                                    until_  = 0;      // when it goes away

    ui::Guide   guide_;
    bool        new_ = false, showGuide_ = false;
    size_t      template_ = 0;
    std::string name_     = "MyGame", location_;

    Updater                  updater_;
    bool                     asked_ = false, later_ = false;  // for a release; put off
    std::vector<std::string> editors_;                        // the update waits for
    double                   look_ = 0;                       // for them again

    std::function<void()> next_;  // run between frames: dialogs wait there
};

}  // namespace mst
