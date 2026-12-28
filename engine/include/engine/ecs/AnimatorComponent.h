#pragma once

#include <memory>
#include <string>

#include "engine/animation/Animator.h"
#include "engine/animation/AnimationClip.h"
#include "engine/animation/AnimatorController.h"
#include "engine/animation/graph/AnimationGraph.h"
#include "engine/resources/ModelData.h"

namespace se {

// Component for entities with skeletal animation.
// Supports simple clip playback, a full state machine via AnimatorController, or a graph made in
// the editor (.animgraph), which then takes the place of both.
// AnimationSystem auto-ticks this component every frame.
struct AnimatorComponent {
    std::unique_ptr<Animator> animator;
    std::shared_ptr<AnimationClip> currentClip;
    std::shared_ptr<SkinnedModelData> modelData;
    std::shared_ptr<AnimatorController> controller;
    // A pose shared by many (a crowd's figures on the same frame of the same clip): its bone
    // matrices in place of the animator's own, worked out once for all of them. As cluster
    // geometry it is handed to the GPU once a frame however many it poses (RenderSystem).
    // Null: the animator's own.
    std::shared_ptr<const std::vector<glm::mat4>> sharedPose;
    
    std::string ClipFile;  // the clip to start with, for scene files (ComponentRegistry)
    std::string GraphFile;  // the graph to start with, likewise: PlayGraph
    std::shared_ptr<anim::AnimationGraph> graph;
    bool autoPlay = true;
    bool playing = false;
    float speed = 1.0f;
    bool loop = true;
    
    // State machine state
    std::string currentStateName;
    
    AnimatorComponent() = default;
    AnimatorComponent(const AnimatorComponent&) = delete;
    AnimatorComponent& operator=(const AnimatorComponent&) = delete;
    AnimatorComponent(AnimatorComponent&&) = default;
    AnimatorComponent& operator=(AnimatorComponent&&) = default;
    
    // Initialize with model skeleton data
    void Init(std::shared_ptr<SkinnedModelData> data) {
        modelData = data;
        if (modelData) {
            animator = std::make_unique<Animator>(modelData.get());
        }
    }
    
    // Set an AnimatorController for state machine animation
    void SetController(std::shared_ptr<AnimatorController> ctrl) {
        controller = ctrl;
        if (controller && animator) {
            currentStateName = controller->GetDefaultStateName();
            auto* state = controller->GetState(currentStateName);
            if (state && state->Clip) {
                Play(state->Clip, state->Loop);
                speed = state->Speed;
            }
        }
    }
    
    // Simple clip playback (works without controller)
    void Play(std::shared_ptr<AnimationClip> clip, bool loopAnim = true) {
        currentClip = clip;
        loop = loopAnim;
        if (animator && clip) {
            animator->Play(clip, loopAnim);
            playing = true;
        }
    }
    
    // High-level: Load and play animation from file path
    bool PlayClip(const std::string& path, bool loopAnim = true);
    
    // Loads a graph (.animgraph) and plays it from its start. Init comes first.
    bool PlayGraph(const std::string& path);
    
    // Crossfade to a new clip with smooth transition
    void CrossfadeTo(std::shared_ptr<AnimationClip> clip, float duration = 0.25f, bool loopAnim = true) {
        if (animator && clip) {
            animator->Crossfade(clip, duration, loopAnim);
            currentClip = clip;
            loop = loopAnim;
            playing = true;
        }
    }
    
    // Load and crossfade to animation from path
    bool CrossfadeToClip(const std::string& path, float duration = 0.25f, bool loopAnim = true);
    
    void Stop() {
        if (animator) {
            animator->Stop();
            playing = false;
        }
    }
    
    void Pause() {
        if (animator) {
            animator->Pause();
        }
    }
    
    void Resume() {
        if (animator) {
            animator->Resume();
        }
    }
    
    // Called by AnimationSystem (not by user code)
    void Update(float deltaTime) {
        if (!animator || !playing) return;
        if (graph) {
            UpdateGraph(deltaTime * speed);
            return;
        }
        
        animator->SetSpeed(speed);
        animator->Update(deltaTime);
        
        // Check state machine transitions
        if (controller && !currentStateName.empty()) {
            float normalizedTime = GetNormalizedTime();
            auto* transition = controller->FindTransition(currentStateName, normalizedTime);
            if (transition) {
                TransitionTo(transition->ToState, transition->TransitionDuration);
            }
        }
    }
    
    // Parameters of the graph and of the controller
    void SetBool(const std::string& name, bool value) {
        if (graph) graph->SetBool(name, value);
        if (controller) controller->SetBool(name, value);
    }
    
    void SetFloat(const std::string& name, float value) {
        if (graph) graph->SetFloat(name, value);
        if (controller) controller->SetFloat(name, value);
    }
    
    void SetInt(const std::string& name, int value) {
        if (graph) graph->SetInt(name, value);
        if (controller) controller->SetInt(name, value);
    }
    
    void SetTrigger(const std::string& name) {
        if (graph) graph->SetTrigger(name);
        if (controller) controller->SetTrigger(name);
    }
    
    // Force transition to a specific state (with crossfade)
    void TransitionTo(const std::string& stateName, float transitionDuration = 0.25f) {
        if (!controller || !animator) return;
        
        auto* state = controller->GetState(stateName);
        if (state && state->Clip) {
            currentStateName = stateName;
            speed = state->Speed;
            CrossfadeTo(state->Clip, transitionDuration, state->Loop);
        }
    }
    
    const std::vector<glm::mat4>& GetBoneMatrices() const {
        static std::vector<glm::mat4> empty;
        if (sharedPose) return *sharedPose;
        return animator ? animator->GetBoneMatrices() : empty;
    }
    
    bool HasBones() const {
        return modelData && modelData->HasSkeleton();
    }
    
    float GetNormalizedTime() const {
        if (!animator || !currentClip) return 0.0f;
        float duration = currentClip->GetDurationInSeconds();
        if (duration <= 0.0f) return 0.0f;
        return animator->GetCurrentTime() / duration;
    }
    
    const std::string& GetCurrentStateName() const {
        return currentStateName;
    }
    
private:
    void UpdateGraph(float deltaTime);
};

}  // namespace se
