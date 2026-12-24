#include <spdlog/sinks/callback_sink.h>

#include <ctime>

#include "Panels.h"
#include "engine/Log.h"
#include "engine/console/ConsoleSystem.h"
#include "engine/ui/ImGuiTheme.h"

namespace mst {

namespace {
constexpr size_t kMaxRows = 5000;
}

ConsolePanel::ConsolePanel() {
    auto sink = std::make_shared<spdlog::sinks::callback_sink_mt>(
        [in = incoming_](const spdlog::details::log_msg& message) {
            const std::time_t time = spdlog::log_clock::to_time_t(message.time);
            std::tm           day{};
#ifdef _WIN32
            localtime_s(&day, &time);
#else
            localtime_r(&time, &day);
#endif
            char clock[16];
            std::strftime(clock, sizeof(clock), "%H:%M:%S", &day);
            Row row;
            row.level = message.level >= spdlog::level::err    ? 2
                        : message.level == spdlog::level::warn ? 1
                                                               : 0;
            row.time  = clock;
            row.text.assign(message.payload.data(), message.payload.size());
            std::scoped_lock hold(in->lock);
            in->rows.push_back(std::move(row));
        });
    sink->set_level(spdlog::level::info);
    se::Logger()->sinks().push_back(sink);
    sink_ = sink;
}

ConsolePanel::~ConsolePanel() {
    std::erase(se::Logger()->sinks(),
               std::static_pointer_cast<spdlog::sinks::callback_sink_mt>(sink_));
}

void ConsolePanel::Run(const std::string& command) {
    auto&        console = se::ConsoleSystem::Get();
    const size_t before  = console.GetOutputLineCount();
    se::Logger()->info("> {}", command);
    if (!console.Execute(command)) SE_LOG_WARN("Unknown command: {}", command);
    const size_t after = console.GetOutputLineCount();
    for (const auto& line :
         console.GetOutputLinesRangeSnapshot(before, after > before ? after - before : 0))
        se::Logger()->info("{}", line);
}

const std::deque<ConsolePanel::Row>& ConsolePanel::Rows() {
    {
        std::scoped_lock hold(incoming_->lock);
        for (auto& row : incoming_->rows) {
            ++count_[row.level];
            row.number = ++last_;
            rows_.push_back(std::move(row));
        }
        incoming_->rows.clear();
    }
    while (rows_.size() > kMaxRows) --count_[rows_.front().level], rows_.pop_front();
    return rows_;
}

void ConsolePanel::Draw() {
    Rows();

    if (!ImGui::Begin("Console")) {
        ImGui::End();
        return;
    }
    static const char*  names[3]  = {"Info", "Warnings", "Errors"};
    static const ImVec4 colors[3] = {se::theme::TextMuted, se::theme::Warning, se::theme::Error};
    for (int i = 0; i < 3; ++i) {
        const std::string label =
            std::string(names[i]) + " " + std::to_string(count_[i]) + "###" + names[i];
        if (i) ui::Space(0.35f);
        if (ui::TextButton(label.c_str(), ui::Icon::None, show_[i])) show_[i] = !show_[i];
    }
    ui::Space(0.6f);
    const float clear = ui::ButtonWidth("Clear");
    ui::SearchBox("##filter", filter_, "Filter",
                  std::max(ui::Em(6), ImGui::GetContentRegionAvail().x - clear - ui::Em(0.5f)));
    ui::Space(0.5f);
    if (ui::TextButton("Clear")) rows_.clear(), std::fill(std::begin(count_), std::end(count_), 0);

    const float input = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, se::theme::Background);
    if (ImGui::BeginChild("rows", {0, -input}, ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
        std::vector<const Row*> shown;
        for (const auto& row : rows_)
            if (show_[row.level] &&
                (filter_.empty() || row.text.find(filter_) != std::string::npos))
                shown.push_back(&row);
        const bool       atEnd = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f;
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(shown.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const Row&   row = *shown[static_cast<size_t>(i)];
                const ImVec2 at  = ImGui::GetCursorScreenPos();
                ImGui::PushID(i);
                if (ImGui::Selectable("##row")) ImGui::SetClipboardText(row.text.c_str());
                ui::Tip("Click to copy");
                ImGui::PopID();
                ImDrawList* list = ImGui::GetWindowDrawList();
                list->AddText(at, ImGui::GetColorU32(se::theme::TextMuted), row.time.c_str());
                list->AddCircleFilled({at.x + ui::Em(5.0f), at.y + ui::Em(0.5f)}, ui::Em(0.22f),
                                      ImGui::GetColorU32(colors[row.level]));
                list->AddText({at.x + ui::Em(5.8f), at.y},
                              ImGui::GetColorU32(row.level ? colors[row.level] : se::theme::Text),
                              row.text.c_str());
            }
        }
        if (atEnd) ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::SetNextItemWidth(-1);
    if (ui::InputText("##command", command_, "Type a command",
                      ImGuiInputTextFlags_EnterReturnsTrue) &&
        !command_.empty()) {
        Run(command_);
        command_.clear();
        ImGui::SetKeyboardFocusHere(-1);
    }
    ImGui::End();
}

}  // namespace mst
