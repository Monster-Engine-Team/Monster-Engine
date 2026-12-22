#pragma once
/**
 * SkinFit.h - A skinned model's bind pose reshaped once, when it is loaded.
 *
 * FitProportions gives it limbs as long as another body's: the skin is drawn out along each limb and
 * keeps its thickness; hands, feet and head keep their size. SpreadTwistWeights gives twist bones that
 * carry no skin their share of the limb, so that a turning hand does not pinch the forearm.
 * BindLooseSkin, EaseWeights and SettleFootWeights mend what a program that skins models gets wrong:
 * vertices on no bone, skin torn between two bones, heels on the shin. RepairSkin does all of it in the
 * order it has to be done in.
 */

#include "engine/animation/SkeletonRetarget.h"

namespace se::anim {

// How far each part goes to the reference's length: 0 stays as it is, 1 all the way. (Legs: until the
// hips stand as high as the reference's over the ground.)
struct ProportionFit {
    float legs = 0.0f, arms = 0.0f, trunk = 0.0f;
};

// `body` is the model's own (RetargetBody::FromModel) and is brought up to date.
void FitProportions(SkinnedModelData& data, RetargetBody& body, const RetargetBody& reference, const ProportionFit& fit);

// Returns how many vertices got a share. Twist bones that already carry skin are left alone.
int SpreadTwistWeights(SkinnedModelData& data, const RetargetBody& body);

// A vertex on no bone stays where the file has it while the body walks away, and drags its triangles
// along: it gets the weights of the vertices round it. Returns how many there were.
int BindLooseSkin(SkinnedModelData& data, const RetargetBody& body);

// Where the skin goes over from one bone to another in too short a way it tears when the joint bends,
// the more the further from the joint (a sleeve that is one with the jacket far under the shoulder).
// The way over is made as long as it takes for a limb bent as far as it goes to draw no edge out by more
// than `most` times its length on top of its own; one that is long enough already is left as it is.
// Returns how many vertices changed. most <= 0: none.
int EaseWeights(SkinnedModelData& data, const RetargetBody& body, float most = 1.5f);

// Skin under the ankle follows the foot, not the shin: all of it from half way down to the sole. (Models
// skinned by a program often have the heel of a boot on the shin, and it goes through the floor as soon
// as the ankle bends.) Returns how many vertices changed; `body` is brought up to date (its soles).
int SettleFootWeights(SkinnedModelData& data, RetargetBody& body);

// All of it: loose skin, tears, heels, twist bones. How many vertices each changed.
struct SkinRepairs {
    int loose = 0, eased = 0, heels = 0, twist = 0;
};
SkinRepairs RepairSkin(SkinnedModelData& data, RetargetBody& body);

// A twist bone (its name has "twist" in it) of a limb: how much of the driver's turn it takes, by where
// it sits along the limb. False: not one.
bool TwistShare(const RetargetBody& body, int bone, int& driver, int& tip, float& share);

}  // namespace se::anim
