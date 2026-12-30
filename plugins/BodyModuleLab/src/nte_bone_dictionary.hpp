#pragma once
#include <string>

namespace body_module_lab {

// Bump this version marker whenever built-in NTE bone dictionary expands so
// existing state/plugins/nekoniko.body-module-lab/BoneDictionary.json auto-upgrades unless user customized it.
inline constexpr const char* kNteBoneDictMarker = "\"nte_dict_rev\": 4";

// Complete NTE (UE 5.6.1) BoneDictionary verified against all 512 unique bone stems across NTE rigs:
// - Standard Bip001-* / Bone-L/R-*-Twist* (including independent Fingers & Toes)
// - Chest: Bn_l/r_breast_001/002, Bn_breast_l/r, Bn_l/r_xiong_001/002
// - Hips & Legs: BM_Butt_*, BM_ButtOuter_*, BM_ButtFront_*, Bn_l/r_butt_001, Bn_l/r_thighroot*,
//   Bn_l/r_MFthighMF, BM_Thigh_BackUp_*, Bn_l/r_legMuscleA..D_001, Bn_l/r_calfMF, BM_Calf_BackLow_*,
//   BM_Knee_*, Bn_*KneeMF, Bn_l/r_*Toe_001 (5 individual toes), Bn_weiba / add_Bn_*weici (Tail)
// - Torso & Arms: Bip001-Spine/Spine1/Spine2/Pelvis/Clavicle, BM_Shoulder_*, BM_UpperArm_Mid_*,
//   Bn_l/r_armMuscle_001, BM_Elbow_*, Bn_l/r_Elbow*, Bip001-L/R-Finger0..4
// - Head & Hair: Bip001-Head/Neck, Bn_dingfa/daimao, Bn_*liuhai/cefa/binfa/suifa/jianfa,
//   Bn_*hair*/houfa/huofa/mawei(L+R)/bianzi, Bn_L/R_jiao (Horns), Ears, Eyes
// - Outfit (anti-clipping): Chest ornaments, Skirt/Cloth, Sleeves/Armwear, Collar/Neckwear, Bows & Accessories
// Note: NTE facial expressions (jawOpen, mouthFunnel, eye_Stretch, etc.) are MorphTargets, which are
// automatically scanned from SkeletalMesh->MorphTargets and exposed in Body + Advanced > Morphs.
inline constexpr const char* kNteBoneDictPart1 = R"JSON({
  "format": "UUEPBS bone dictionary",
  "version": 1,
  "nte_dict_rev": 4,
  "IgnorePrefixes": [
    "add_Bn_", "Bn_", "BM_", "Bone-", "Bip001-", "Bip01-",
    "MOT_", "SUP_", "PRG_", "SCB_", "SBC_", "CC_Base_",
    "J_Bip_C_", "J_Bip_", "J_Sec_", "J_Adj_",
    "Bip001 ", "Bip01 ", "Bip001_", "Bip01_",
    "DEF-", "ORG-", "MCH-", "ValveBiped."
  ],
  "IgnoreSuffixes": [
    "_Bon_end", "_Bon", "_end",
    "_M", ".M", "_C", ".C", "_x", ".x",
    "_SkinJNT", "_jnt", "_bind"
  ],
  "IgnoreStemPrefixes": [
    "addbn", "bn", "bm", "bone", "mixamorig", "ccbase",
    "jbipc", "jbip", "jsec", "jadj",
    "bip001", "bip01", "def", "org", "valvebiped"
  ],
  "HelperWords": [
    "twist", "roll", "jiggle", "bend", "share", "helper",
    "stretch", "part", "correct", "thicker", "volume", "fix"
  ],

  "Groups": [
    {
      "Section": "Chest",
      "Title": "Breasts",
      "Bones": [
        "=Bn_l_breast_001", "=Bn_r_breast_001",
        "=Bn_L_breast_001", "=Bn_R_breast_001",
        "=Bn_l_breast_01", "=Bn_r_breast_01",
        "=Bn_breast_l", "=Bn_breast_r",
        "=Bn_breast_L", "=Bn_breast_R",
        "=Bn_l_breast", "=Bn_r_breast",
        "=Bn_breast_l_001", "=Bn_breast_r_001",
        "=Bn_l_xiong_001", "=Bn_r_xiong_001",
        "=Bn_L_xiong_001", "=Bn_R_xiong_001",
        "=Bn_l_xiong_01", "=Bn_r_xiong_01",
        "=Bn_xiong_l", "=Bn_xiong_r",
        "=BM_Breast_L_Bon", "=BM_Breast_R_Bon",
        "=add_Bn_l_breast_001", "=add_Bn_r_breast_001",
        "=add_Bn_l_xiong_001", "=add_Bn_r_xiong_001",
        "boob", "breast", "breast001", "breast01", "breast1",
        "bust1", "bust", "xiong001", "xiong01", "xiong1", "xiong",
        "pectoral", "breastbase", "chestbreast",
        "*oppai*", "*rufang*"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Overall breast size (drives root breast physics bones across all NTE rigs and unlocks full Chest shape sliders)."
    },
    {
      "Section": "Chest",
      "Title": "Breast tips",
      "Bones": [
        "=Bn_l_breast_002", "=Bn_r_breast_002",
        "=Bn_L_breast_002", "=Bn_R_breast_002",
        "=Bn_l_breast_02", "=Bn_r_breast_02",
        "=Bn_l_breast_003", "=Bn_r_breast_003",
        "=Bn_l_xiong_002", "=Bn_r_xiong_002",
        "=Bn_L_xiong_002", "=Bn_R_xiong_002",
        "breast002", "breast02", "breast2", "xiong002", "xiong02"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Secondary front breast bones for sharper, fuller or rounder front volume."
    },
    {
      "Section": "Chest",
      "Title": "Nipples",
      "Bones": ["nipp", "nipple", "nipple#", "*nipple*", "nipp#"],
      "Children": "scale_too",
      "Hint": "Nipple size."
    },

    {
      "Section": "Hips & Legs",
      "Title": "Butt",
      "Bones": [
        "=BM_Butt_L_Bon", "=BM_Butt_R_Bon",
        "=Bn_l_butt_001", "=Bn_r_butt_001",
        "=Bn_L_butt_001", "=Bn_R_butt_001",
        "=Bn_l_butt_01", "=Bn_r_butt_01",
        "=Bn_butt_l", "=Bn_butt_r",
        "=Bn_l_tun_001", "=Bn_r_tun_001",
        "=Bn_l_pigu_001", "=Bn_r_pigu_001",
        "butt", "butt001", "butt01", "butt1",
        "glute", "buttock", "gluteus", "buttcheek",
        "*glute*", "*buttock*", "*pigu*", "*shiri*", "*tunbu*"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Main glute volume (unlocks Butt width/roundness/lift/push/spacing shape sliders)."
    },
    {
      "Section": "Hips & Legs",
      "Title": "Outer hips",
      "Bones": [
        "=BM_ButtOuter_L_Bon", "=BM_ButtOuter_R_Bon",
        "=Bn_l_thighrootce", "=Bn_r_thighrootce",
        "=Bn_L_thighrootce", "=Bn_R_thighrootce"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Outer hip / pear-shape fullness (BM_ButtOuter / Bn_thighrootce)."
    },
    {
      "Section": "Hips & Legs",
      "Title": "Front hips",
      "Bones": [
        "=BM_ButtFront_L_Bon", "=BM_ButtFront_R_Bon",
        "=Bn_l_thighroot", "=Bn_r_thighroot",
        "=Bn_L_thighroot", "=Bn_R_thighroot"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Front hip / thigh root fullness (BM_ButtFront / Bn_thighroot)."
    },
    {
      "Section": "Hips & Legs",
      "Title": "Thighs",
      "Bones": ["=Bip001-*-Thigh", "thigh", "upleg", "upperleg", "thighbend", "thigh#", "thighstretch", "*datui*", "*momo*"],
      "Extra": ["=Bone-L-Thigh-Twist", "=Bone-L-Thigh-Twist1", "=Bone-R-Thigh-Twist", "=Bone-R-Thigh-Twist1", "*dtui*", "thighjiggle#"],
      "Helpers": true,
      "Children": "keep_size",
      "Hint": "Upper legs. Use XYZ or Thigh thickness/width/depth/gap sliders below."
    },
    {
      "Section": "Hips & Legs",
      "Title": "Thigh flesh",
      "Bones": [
        "=BM_Thigh_BackUp_L_Bon", "=BM_Thigh_BackUp_R_Bon",
        "=Bn_l_MFthighMF", "=Bn_r_MFthighMF",
        "=Bn_L_MFthighMF", "=Bn_R_MFthighMF",
        "=Bn_l_legMuscleA_001", "=Bn_r_legMuscleA_001",
        "=Bn_l_legMuscleB_001", "=Bn_r_legMuscleB_001",
        "=Bn_l_legMuscleC_001", "=Bn_r_legMuscleC_001",
        "=Bn_l_legMuscleD_001", "=Bn_r_legMuscleD_001"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Thigh muscle / back-upper thigh meatiness (BM_Thigh_BackUp / Bn_MFthighMF / Bn_legMuscle)."
    },
    {
      "Section": "Hips & Legs",
      "Title": "Knees",
      "Bones": [
        "=BM_Knee_In_L_Bon", "=BM_Knee_In_R_Bon",
        "=BM_Knee_Out_L_Bon", "=BM_Knee_Out_R_Bon",
        "=Bn_l_kneeAvg_001", "=Bn_r_kneeAvg_001",
        "=Bn_l_kneeupMF", "=Bn_r_kneeupMF",
        "=Bn_l_kneedownMF", "=Bn_r_kneedownMF",
        "=Bn_lb_KneeMF", "=Bn_rb_KneeMF",
        "=Bn_lf_KneeMF", "=Bn_rf_KneeMF"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Knee contour / volume helper bones."
    },
    {
      "Section": "Hips & Legs",
      "Title": "Calves",
      "Bones": ["=Bip001-*-Calf", "calf", "lowerleg", "leg", "shin", "calf#", "legstretch", "knee", "*xiaotui*"],
      "Extra": ["=Bone-L-Calf-Twist", "=Bone-L-Calf-Twist1", "=Bone-R-Calf-Twist", "=Bone-R-Calf-Twist1", "*xtui*"],
      "Helpers": true,
      "Children": "keep_size",
      "Hint": "Lower legs."
    },
    {
      "Section": "Hips & Legs",
      "Title": "Calf flesh",
      "Bones": [
        "=BM_Calf_BackLow_L_Bon", "=BM_Calf_BackLow_R_Bon",
        "=Bn_l_calfMF", "=Bn_r_calfMF",
        "=Bn_L_calfMF", "=Bn_R_calfMF"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Calf muscle / lower calf fullness (BM_Calf_BackLow / Bn_calfMF)."
    },
    {
      "Section": "Hips & Legs",
      "Title": "Feet",
      "Bones": ["=Bip001-*-Foot", "foot", "foot#", "ankle"],
      "Children": "scale_too",
      "Hint": "Feet and toes."
    },
    {
      "Section": "Hips & Legs",
      "Title": "Toes",
      "Bones": [
        "=Bip001-L-Toe0", "=Bip001-R-Toe0",
        "=Bn_l_bigtoe_001", "=Bn_r_bigtoe_001",
        "=Bn_l_indexToe_001", "=Bn_r_indexToe_001",
        "=Bn_l_middleToe_001", "=Bn_r_middleToe_001",
        "=Bn_l_ringToe_001", "=Bn_r_ringToe_001",
        "=Bn_l_pinkyToe_001", "=Bn_r_pinkyToe_001",
        "=Bn_l_toe_001", "=Bn_r_toe_001",
        "=add_Bn_l_jiaozhi01", "=add_Bn_r_jiaozhi01",
        "=add_Bn_l_jiaozhi", "=add_Bn_r_jiaozhi"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Independent toe bones (including 5-toe rigs)."
    },
    {
      "Section": "Hips & Legs",
      "Title": "Tail",
      "Bones": [
        "=Bn_weiba01", "=Bn_weiba001", "=Bn_weiba",
        "=add_Bn_m_weici01", "=add_Bn_m_weici",
        "=add_Bn_l_weici01", "=add_Bn_r_weici01",
        "=add_Bn_l_weici", "=add_Bn_r_weici",
        "tail", "tail01", "tail001", "tail1", "*weiba*"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Tail / tail spikes root bones."
    },
)JSON";

inline constexpr const char* kNteBoneDictPart2 = R"JSON(
    {
      "Section": "Torso",
      "Title": "Rib cage",
      "Bones": ["=Bip001-Spine2", "spine02", "spine2", "chestlower", "chest", "abdomenupper", "spine002", "ribs", "ribcage"],
      "Children": "keep_size",
      "Hint": "Upper torso / rib cage. Arms, neck and breasts keep their size while moving with it."
    },
    {
      "Section": "Torso",
      "Title": "Upper waist",
      "Bones": ["=Bip001-Spine1"],
      "Children": "keep_size",
      "Hint": "Mid-upper waist / solar plexus (Bip001-Spine1)."
    },
    {
      "Section": "Torso",
      "Title": "Waist",
      "Bones": ["=Bip001-Spine", "spine01", "abdomenlower", "abdomen", "spine", "spine001", "waist", "spine1", "*yaobu*", "*koshi*"],
      "Children": "keep_size",
      "Hint": "Lower torso / waistline."
    },
    {
      "Section": "Torso",
      "Title": "Belly",
      "Bones": ["belly", "belly#", "stomach", "tummy", "*belly*", "*fubu*"],
      "Children": "scale_too",
      "Hint": "Belly / stomach soft-body bone."
    },
    {
      "Section": "Torso",
      "Title": "Hips",
      "Bones": ["=Bip001-Pelvis", "pelvis", "hips", "hip", "pelvis#"],
      "Children": "keep_size",
      "Hint": "Pelvis width. Legs, butt and spine keep their size."
    },
    {
      "Section": "Torso",
      "Title": "Shoulders",
      "Bones": ["=Bip001-*-Clavicle", "clavicle", "shoulder", "collar", "clavicle#", "scapula"],
      "Children": "keep_size",
      "Hint": "Collarbones / shoulder width."
    },
    {
      "Section": "Torso",
      "Title": "Shoulder pads",
      "Bones": [
        "=BM_Shoulder_Front_L_Bon", "=BM_Shoulder_Front_R_Bon",
        "=BM_Shoulder_Back_L_Bon", "=BM_Shoulder_Back_R_Bon",
        "=BM_Shoulder_Out_L_Bon", "=BM_Shoulder_Out_R_Bon"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Shoulder flesh / deltoid contour (BM_Shoulder_Front/Back/Out)."
    },

    {
      "Section": "Arms",
      "Title": "Upper arms",
      "Bones": ["=Bip001-*-UpperArm", "upperarm", "arm", "shldrbend", "upperarm#", "armstretch", "*dabi*"],
      "Extra": ["=Bone-L-UpperArm-Twist", "=Bone-L-UpperArm-Twist1", "=Bone-R-UpperArm-Twist", "=Bone-R-UpperArm-Twist1"],
      "Helpers": true,
      "Children": "keep_size",
      "Hint": "Upper arms."
    },
    {
      "Section": "Arms",
      "Title": "Arm muscles",
      "Bones": [
        "=BM_UpperArm_Mid_L_Bon", "=BM_UpperArm_Mid_R_Bon",
        "=Bn_l_armMuscle_001", "=Bn_r_armMuscle_001",
        "=Bn_L_armMuscle_001", "=Bn_R_armMuscle_001"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Upper arm muscle helpers (BM_UpperArm_Mid / Bn_armMuscle)."
    },
    {
      "Section": "Arms",
      "Title": "Elbows",
      "Bones": [
        "=BM_Elbow_In_L_Bon", "=BM_Elbow_In_R_Bon",
        "=BM_Elbow_Out_L_Bon", "=BM_Elbow_Out_R_Bon",
        "=BM_Elbow_Up_L_Bon", "=BM_Elbow_Up_R_Bon",
        "=BM_Elbow_Low_L_Bon", "=BM_Elbow_Low_R_Bon",
        "=Bn_l_Elbow", "=Bn_r_Elbow",
        "=Bn_l_elbowAvg_001", "=Bn_r_elbowAvg_001",
        "=Bn_l_elbowPush_001", "=Bn_r_elbowPush_001"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Elbow volume helpers."
    },
    {
      "Section": "Arms",
      "Title": "Forearms",
      "Bones": ["=Bip001-*-Forearm", "lowerarm", "forearm", "forearmbend", "lowerarm#", "forearmstretch", "elbow", "*xiaobi*"],
      "Extra": ["=Bone-L-ForeArm-Twist", "=Bone-L-ForeArm-Twist1", "=Bone-R-ForeArm-Twist", "=Bone-R-ForeArm-Twist1"],
      "Helpers": true,
      "Children": "keep_size",
      "Hint": "Forearms."
    },
    {
      "Section": "Arms",
      "Title": "Hands",
      "Bones": ["=Bip001-*-Hand", "hand", "hand#", "wrist"],
      "Children": "scale_too",
      "Hint": "Hands and fingers."
    },
    {
      "Section": "Arms",
      "Title": "Fingers",
      "Bones": [
        "=Bip001-L-Finger0", "=Bip001-R-Finger0",
        "=Bip001-L-Finger1", "=Bip001-R-Finger1",
        "=Bip001-L-Finger2", "=Bip001-R-Finger2",
        "=Bip001-L-Finger3", "=Bip001-R-Finger3",
        "=Bip001-L-Finger4", "=Bip001-R-Finger4"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "All 10 finger root bones for independent finger length and thickness."
    },

    {
      "Section": "Head & Neck",
      "Title": "Head",
      "Bones": ["=Bip001-Head", "head", "head#"],
      "Children": "scale_too",
      "Hint": "Whole head including face and attached hair."
    },
    {
      "Section": "Head & Neck",
      "Title": "Neck",
      "Bones": ["=Bip001-Neck", "neck01", "neck", "necklower", "neck1", "neck#"],
      "Helpers": true,
      "Children": "keep_size",
      "Hint": "Neck length and thickness; the head keeps its size."
    },
    {
      "Section": "Head & Neck",
      "Title": "Top hair",
      "Bones": ["=Bn_dingfa01", "=Bn_dingfa", "=Bn_hair_daimao01", "=Bn_hair_daimao"],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Ahoge / top hair strand."
    },
    {
      "Section": "Head & Neck",
      "Title": "Bangs & Side hair",
      "Bones": [
        "=Bn_l_cefa01", "=Bn_r_cefa01", "=Bn_l_cefa*01", "=Bn_r_cefa*01",
        "=Bn_l_binfa01", "=Bn_r_binfa01",
        "=Bn_binfa_l_*01", "=Bn_binfa_r_*01",
        "=Bn_l_changbinfa01", "=Bn_r_changbinfa01",
        "=Bn_l_liuhai01", "=Bn_r_liuhai01", "=Bn_m_liuhai01",
        "=Bn_liuhai_*01", "=Bn_liuhaia01", "=Bn_liuhaib01", "=Bn_liuhaic01", "=Bn_liuhaid01",
        "=Bn_suifa_*001", "=Bn_suifa_*01",
        "=Bn_l_jianfa01", "=Bn_r_jianfa01", "=Bn_l_jianfa_001", "=Bn_r_jianfa_001"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Bangs, side locks and shoulder strands root bones."
    },
    {
      "Section": "Head & Neck",
      "Title": "Back hair",
      "Bones": [
        "=Bn_l_hair*_001", "=Bn_r_hair*_001", "=Bn_m_hair*_001",
        "=Bn_houfa*01", "=Bn_huofa*01",
        "=Bn_bianzi*01", "=Bn_bianzi",
        "=Bn_L_mawei01", "=Bn_R_mawei01",
        "=Bn_Lf_mawei01", "=Bn_Ll_mawei01", "=Bn_Lr_mawei01",
        "=Bn_Rf_mawei01", "=Bn_Rl_mawei01", "=Bn_Rr_mawei01"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Main back hair, braids and ponytail root bones."
    },
    {
      "Section": "Head & Neck",
      "Title": "Horns",
      "Bones": ["=Bn_L_jiao01", "=Bn_R_jiao01", "=Bn_L_jiao", "=Bn_R_jiao", "=Bn_*jiao01", "horn1", "horn", "horn#"],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Both horns."
    },
    {
      "Section": "Head & Neck",
      "Title": "Ears",
      "Bones": ["cear01", "ear", "ear#"],
      "Children": "scale_too",
      "Hint": "Both ears."
    },
    {
      "Section": "Head & Neck",
      "Title": "Eyes",
      "Bones": ["ceye", "eye", "eyeball", "eye#"],
      "Children": "scale_too",
      "Hint": "Eyeballs."
    },

    {
      "Section": "Outfit",
      "Title": "Chest ornaments",
      "Bones": ["=Bn_chestFly*01", "=Bn_chestFly*", "=Bn_chestLine*01", "=ChestBow", "=Bn_gongpai01", "=Bn_lalian01"],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Chest ribbons/straps/zippers (adjust if clipping occurs after enlarging breasts)."
    },
    {
      "Section": "Outfit",
      "Title": "Skirt",
      "Bones": [
        "=Bn_*qun*001", "=Bn_*qun*01", "=Bn_*qunbai*01", "=Bn_qunbai_*01",
        "=Bn_qunA_001", "=Bn_qunB_001", "=Bn_qunF*001",
        "=Bn_pelvisCloth*01", "=Bn_m_clothALL", "=Bn_m_clothALL_001",
        "=Bn_*cloth*_001"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Skirt and lower cloth root bones (widen or shift out after enlarging hips/butt to reduce clipping)."
    },
    {
      "Section": "Outfit",
      "Title": "Sleeves & Armwear",
      "Bones": [
        "=Bn_xiuzi_*01", "=Bn_xiuzi_l", "=Bn_xiuzi_r",
        "=Bn_r_xiuzi", "=Bn_l_xiuzi",
        "=add_Bn_l_xiuziu*01", "=add_Bn_r_xiuziu*01",
        "=add_Bn_l_xiuzid*01", "=add_Bn_r_xiuzid*01",
        "=Bn_*xiu*_001", "=Bn_xiu*01", "=Bn_xiuSec_*", "=Bn_r_xiuALL", "=Bn_l_xiuALL",
        "=Bn_l_xiudai01", "=Bn_r_xiudai01",
        "=Bn_bijia_l", "=Bn_bijia_r",
        "=Bn_armFly*01", "=Bn_armLeaf*01", "=Bn_ArmTree*01"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Sleeves, cuffs and arm armor root bones."
    },
    {
      "Section": "Outfit",
      "Title": "Collar & Neckwear",
      "Bones": [
        "=Bn_b_yiling01", "=Bn_b_yiling", "=Bn_r_yiling01", "=Bn_r_yiling", "=Bn_l_yiling01",
        "=Bn_lingdai01", "=Bn_lingdai",
        "=Bn_*neck*_001", "=Bn_neck_L01", "=Bn_neck_R01"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Collars, ties and neckwear cloth bones."
    },
    {
      "Section": "Outfit",
      "Title": "Bows & Accessories",
      "Bones": [
        "=Bn_*hudiejie*01", "=Bn_hudiejie", "=Bn_L_hudiejie", "=Bn_R_hudiejie",
        "=Bn_huajie*01", "=Bn_jie_*01",
        "=Bn_guajian*01", "=Bn_guajian", "=Bn_shipin_*01", "=Bn_toushi*01",
        "=Bn_tuishi_l", "=Bn_tuishi_r", "=Bn_legFlower*01", "=Bn_legFly*01",
        "=Bn_l_legProp_001", "=Bn_r_legProp_001", "=Bn_l_footProp_001", "=Bn_r_footProp_001",
        "=Bn_l_shoes_001", "=Bn_r_shoes_001", "=Bn_l_xiedai01", "=Bn_r_xiedai01",
        "=Bn_l_shoudai01", "=Bn_r_shoudai01",
        "=add_Bn_r_shouhuan01", "=add_Bn_l_shouhuan01", "=add_Bn_r_jiaohuan01", "=add_Bn_l_jiaohuan01",
        "=Bn_*fly*_001", "=Bn_flyAll*01", "=Bn_flower*01", "=Bn_shuye*01",
        "=Bn_l_handA_001", "=Bn_r_handA_001", "=Bn_l_handB_001", "=Bn_r_handB_001",
        "=Bn_*_ball*_001"
      ],
      "MatchAll": true,
      "Children": "scale_too",
      "Hint": "Ribbons, bows, pendants, headwear, leg/shoe straps and bracelets."
    },

    { "Section": "Muscles", "Title": "Deltoids", "Bones": ["*deltoid*", "delt", "delt#", "*shoulderdelt*"], "MatchAll": true, "Children": "scale_too", "Hint": "Shoulder muscle helper bones." },
    { "Section": "Muscles", "Title": "Biceps", "Bones": ["*bicep*"], "MatchAll": true, "Children": "scale_too", "Hint": "Biceps helper bones." },
    { "Section": "Muscles", "Title": "Triceps", "Bones": ["*tricep*"], "MatchAll": true, "Children": "scale_too", "Hint": "Triceps helper bones." },
    { "Section": "Muscles", "Title": "Pecs", "Bones": ["*pectoral*", "pec", "pec#", "pecs", "*pecs*", "*claviclepec*", "*chestmuscle*"], "MatchAll": true, "Children": "scale_too", "Hint": "Chest muscle helper bones." },
    { "Section": "Muscles", "Title": "Lats", "Bones": ["*latissimus*", "lat", "lats", "lat#", "*lats"], "MatchAll": true, "Children": "scale_too", "Hint": "Latissimus (back width) helper bones." },
    { "Section": "Muscles", "Title": "Traps", "Bones": ["*trapezius*", "trap", "traps", "trap#"], "MatchAll": true, "Children": "scale_too", "Hint": "Trapezius helper bones." },
    { "Section": "Muscles", "Title": "Serratus", "Bones": ["*serratus*"], "MatchAll": true, "Children": "scale_too", "Hint": "Serratus helper bones." },
    { "Section": "Muscles", "Title": "Abs", "Bones": ["abs", "abs#", "*abdominis*", "*sixpack*"], "MatchAll": true, "Children": "scale_too", "Hint": "Abdominal muscle helper bones." },
    { "Section": "Muscles", "Title": "Obliques", "Bones": ["*oblique*"], "MatchAll": true, "Children": "scale_too", "Hint": "Oblique helper bones." },
    { "Section": "Muscles", "Title": "Quads", "Bones": ["*quadricep*", "*quads*", "quad", "quad#"], "MatchAll": true, "Children": "scale_too", "Hint": "Front thigh muscle helper bones." },
    { "Section": "Muscles", "Title": "Hamstrings", "Bones": ["*hamstring*"], "MatchAll": true, "Children": "scale_too", "Hint": "Back thigh muscle helper bones." },
    { "Section": "Muscles", "Title": "Calf muscles", "Bones": ["*gastroc*", "*soleus*"], "MatchAll": true, "Children": "scale_too", "Hint": "Calf muscle helper bones." }
  ],

  "Styles": [
    {
      "Name": "Advanced Skeleton",
      "Detect": ["=Root_M", "hip", "knee", "ankle"],
      "Groups": [
        { "Title": "Hips", "Bones": ["=Root_M"] },
        { "Title": "Waist", "Bones": ["spine1", "spine1part1", "rootpart2", "rootpart1"] },
        { "Title": "Rib cage", "Bones": ["chest", "spine2", "spine3"] },
        { "Title": "Neck", "Bones": ["neck", "neckpart1"] },
        { "Title": "Shoulders", "Bones": ["scapula"] },
        { "Title": "Upper arms", "Bones": ["shoulder"], "Extra": ["shoulderpart#", "*dabi*"] },
        { "Title": "Forearms", "Bones": ["elbow"], "Extra": ["elbowpart#", "*xiaobi*"] },
        { "Title": "Hands", "Bones": ["wrist"] },
        { "Title": "Thighs", "Bones": ["hip"], "Extra": ["hippart#", "*dtui*", "*datui*"] },
        { "Title": "Calves", "Bones": ["knee"], "Extra": ["kneepart#", "*xtui*", "*xiaotui*"] },
        { "Title": "Feet", "Bones": ["ankle"] }
      ]
    }
  ]
})JSON";

inline const std::string& NteBoneDictionaryJson() {
    static const std::string kFull = std::string(kNteBoneDictPart1) + kNteBoneDictPart2;
    return kFull;
}

}  // namespace body_module_lab
