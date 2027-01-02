#pragma once
/**
 * SkinFit.h - A skinned model's bind pose reshaped once, when it is loaded.
 *
 * FitProportions gives it limbs as long as another body's: the skin is drawn out along each limb and
 * keeps its thickness; hands, feet and head keep their size. SizeBones changes the size of any one bone. SpreadTwistWeights gives twist bones that
 * carry no skin their share of the limb, so that a turning hand does not pinch the forearm.
 * BindLooseSkin, FreeStraySkin, EaseWeights, StiffenSmallPieces, SoftenCliffs and SettleFootWeights mend
 * what a program that skins models gets wrong: vertices on no bone, a jacket's side on the arm that hangs
 * beside it, skin torn between two bones, buttons torn in half, heels on the shin. RepairSkin does all of
 * it in the order it has to be done in.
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

// A bone made longer or shorter, thicker or thinner (times what the file has), with all that is under
// it: a hand with its fingers, the head with the hair. The joint itself stays where it is.
struct BoneSize {
    std::string bone;
    float       length = 1.0f, thickness = 1.0f;
};

// Done to the bind pose, so that a bent finger is not sheared. Names the body has not got are left out.
void SizeBones(SkinnedModelData& data, RetargetBody& body, const std::vector<BoneSize>& sizes);

// Returns how many vertices got a share. Twist bones that already carry skin are left alone.
int SpreadTwistWeights(SkinnedModelData& data, const RetargetBody& body);

// A vertex on no bone stays where the file has it while the body walks away, and drags its triangles
// along: it gets the weights of the vertices round it. Returns how many there were.
int BindLooseSkin(SkinnedModelData& data, const RetargetBody& body);

// A program that weighs skin by how near a bone is puts the side of a jacket on the forearm hanging
// beside it, and a pouch on the belt on the arm: raise the arm and the clothes go up with it. Two things:
//  - skin follows an arm (upper arm, forearm, hand) only where it goes round it, and, along the skin from
//    there, as far as the way over from one bone to the other takes;
//  - a piece of its own that lies on a larger one (a pouch, a strap, a button) is on the arm as far as what
//    is under it is.
// What keeps to that already is left as it is. Returns how many vertices changed.
int FreeStraySkin(SkinnedModelData& data, const RetargetBody& body);

// A piece no larger than a button (3 cm on a grown person) moves as one: all of it has the weights it has on
// the whole. Half of a stud on the head and half on the collar is torn by a look aside. Returns how many
// vertices changed.
int StiffenSmallPieces(SkinnedModelData& data, const RetargetBody& body);

// Two neighbours on bones that part (a collar half on the head and half on the shoulder, fingers grown
// together): every edge is judged by how far its ends would come apart with each joint turned as far as it
// goes, and where that is more than `most` times its length the weights there are evened out along the
// skin until it is not. The rest is left as it is. Returns how many vertices changed. most <= 0: none.
int SoftenCliffs(SkinnedModelData& data, const RetargetBody& body, float most = 5.0f);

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

// All of it: loose skin, stray skin, tears, heels, twist bones. How many vertices each changed.
struct SkinRepairs {
    int loose = 0, stray = 0, stiff = 0, soft = 0, eased = 0, heels = 0, twist = 0;
};
SkinRepairs RepairSkin(SkinnedModelData& data, RetargetBody& body);
// The same, read from the disk cache when this skin was mended before (a second of work for a person of 60 000 vertices).
SkinRepairs RepairSkinOnce(SkinnedModelData& data, RetargetBody& body);

// A twist bone (its name has "twist" in it) of a limb: how much of the driver's turn it takes, by where
// it sits along the limb. False: not one.
bool TwistShare(const RetargetBody& body, int bone, int& driver, int& tip, float& share);

}  // namespace se::anim
