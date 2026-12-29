#include "UIEditorContext.h"

#include "engine/Log.h"

namespace ued {

UIEditorContext::UIEditorContext() {
    SE_LOG_INFO("Initializing UIEditorContext");
    
    document_ = se::CreateScope<UIDocument>();
}

UIEditorContext::~UIEditorContext() {
    SE_LOG_INFO("Destroying UIEditorContext");
}

}  // namespace ued
