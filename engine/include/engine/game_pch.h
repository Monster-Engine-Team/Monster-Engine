#pragma once
/**
 * game_pch.h - the precompiled header of a game's code (cmake/MonsterEngine.cmake).
 *
 * The engine's headers that games include the most: read once, and not again for each source file.
 * A game's file still includes what it uses.
 */
#include "se_pch.h"

#include <gtc/constants.hpp>
#include <gtc/matrix_transform.hpp>
#include <gtc/quaternion.hpp>
#include <gtc/type_ptr.hpp>
#include <random>

#include "engine/Application.h"
#include "engine/core/GameModule.h"
#include "engine/ecs/Component.h"
#include "engine/ecs/ComponentSystem.h"
#include "engine/ecs/Entity.h"
#include "engine/ecs/Scene.h"
#include "engine/ecs/SimpleComponents.h"
#include "engine/input/InputManager.h"
#include "engine/renderer/SceneRenderer.h"
#include "engine/ui/scene/SceneUI.h"
#include "engine/ui/scene/UIComponents.h"
