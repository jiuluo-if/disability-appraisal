"""历史条款检索逻辑参考；原子表为待审核草稿。"""
import hashlib
import json
import re
from collections import defaultdict
from pathlib import Path
EXPECTED = '16954f0040492e56a25725400b172e05e4075f79bdb510bef08c7ab9a2a347ab'
STANDARD_FILE_HASH = '4e0381bc20de7e4d94f62428204d1439470d11bf1b902ee708a6a4dea36c0263'
GRADES = frozenset(('重伤一级', '重伤二级', '轻伤一级', '轻伤二级', '轻微伤'))
CHAPTERS = tuple(('5.%d' % n for n in range(1, 13)))
PRINCIPLES = '必须结合国标总则审查因果关系、鉴定时机及多部位损伤；部位专用条款与体表通用条款均应审视，优先考虑适用的部位专用条款；多个已满足条款按标准择重，不能仅以未记载当作排除。'
_ANATOMY = (('5.1', ('颅', '脑', '头皮', '头部', '额骨', '顶骨', '颞骨', '枕骨', '蝶骨', '筛骨', '枕部', '顶部', '颞部', '硬膜下', '硬膜外', '硬脑膜', '蛛网膜', '脊髓', '偏瘫', '截瘫', '四肢瘫', '癫痫')), ('5.2', ('面部', '面颊', '额部', '前额', '颜面', '颊部', '颏部', '下巴', '眉弓', '眉部', '脸部', '唇', '口唇', '面骨', '颧骨', '颧弓', '鼻部', '鼻骨', '鼻腔', '鼻中隔', '牙齿', '牙折', '牙冠', '牙龈', '牙槽', '上颌', '下颌', '颌骨', '眼眶', '眶', '眼睑', '口腔', '舌', '耳廓')), ('5.3', ('耳部', '外耳', '中耳', '内耳', '耳道', '鼓膜', '听骨', '听力', '听觉', '听阈', '耳蜗', '耳鸣', '耳聋')), ('5.4', ('眼部', '眼球', '眼底', '角膜', '虹膜', '晶状体', '玻璃体', '前房', '结膜', '巩膜', '视网膜', '视神经', '视力', '视野', '视觉', '视物模糊')), ('5.5', ('颈部', '颈前', '颈侧', '颈后', '咽部', '咽喉', '喉部', '喉头', '喉软骨', '甲状软骨', '声带', '气管', '食管', '甲状腺')), ('5.6', ('胸部', '胸壁', '胸腔', '胸廓', '胸骨', '锁骨', '肩胛骨', '肋骨', '肋软骨', '肋间', '肺', '胸膜', '气胸', '血胸', '血气胸', '胸腔积液', '胸腔积血', '纵隔', '支气管', '食管', '膈肌', '胸导管', '心脏', '心包', '胸主动脉', '乳房', '乳腺')), ('5.7', ('腹部', '腹壁', '腹腔', '腹膜', '剖腹', '胃', '小肠', '大肠', '十二指肠', '结肠', '空肠', '回肠', '肠系膜', '肠破裂', '肠穿孔', '肝', '脾', '胰', '胆囊', '胆管', '胆道', '肾', '输尿管')), ('5.8', ('骨盆', '髂骨', '坐骨', '耻骨', '骶骨', '尾骨', '髋臼', '盆腔', '会阴', '外阴', '阴道', '子宫', '卵巢', '输卵管', '阴茎', '阴囊', '睾丸', '附睾', '前列腺', '肛门', '肛管', '直肠', '膀胱', '尿道', '早产', '死胎', '胎盘', '流产', '妊娠')), ('5.9', ('脊柱', '脊椎', '颈椎', '胸椎', '腰椎', '骶椎', '尾椎', '椎体', '椎弓', '横突', '棘突', '椎间盘', '寰椎', '枢椎', '齿状突', '肩', '肱骨', '肘', '鹰嘴', '尺骨', '桡骨', '腕关节', '腕部', '手腕', '前臂', '上肢', '下肢', '上臂', '肢体', '胳膊', '大腿', '小腿', '髋', '股骨', '粗隆', '转子', '膝', '髌骨', '胫骨', '腓骨', '踝', '半月板', '交叉韧带', '侧副韧带', '韧带', '跟腱', '肩袖', '臂丛', '正中神经', '桡神经', '尺神经', '坐骨神经', '骶丛', '骨骺', '骺板', '跟骨', '距骨', '跖骨', '趾骨', '跗骨', '骰骨', '楔骨', '足舟骨', '足部', '足背', '脚踝', '脚背', '脚掌', '脚趾', '脚')), ('5.10', ('腕骨', '腕部', '腕关节', '手腕', '舟骨', '月骨', '掌骨', '指骨', '手部', '手掌', '手背', '手指', '拇指', '食指', '中指', '无名指', '小指', '掌指', '指间', '断指')), ('5.12', ('烧伤', '烫伤', '烧烫伤', '冻伤', '电击', '中毒', '异物', '撕脱性骨折', '撕脱骨折', '骨皮质', '休克')))
SURFACE_INPUT_TERMS = ('创口', '伤口', '裂伤', '瘢痕', '擦伤', '挫伤', '划伤', '皮下出血', '血肿', '烧烫伤', '烧伤', '烫伤')
_WOUND_SCAR_TERMS = frozenset(('创口', '伤口', '裂伤', '瘢痕', '划伤'))
_SURFACE_RELATIONS = {'创口': ('创口',), '伤口': ('创口',), '裂伤': ('创口',), '瘢痕': ('瘢痕',), '擦伤': ('擦伤',), '挫伤': ('挫伤',), '划伤': ('创口',), '皮下出血': ('挫伤',), '血肿': ('挫伤',), '烧烫伤': (), '烧伤': (), '烫伤': ()}
_GENERIC = frozenset(('损伤', '骨折', '破裂', '断裂', '缺失', '离断', '功能', '障碍', '畸形', '出血', '皮肤', '骨', '伤', '面部', '头部', '手', '手部', '肢体'))
_OTHER_TEXT_CUES = ('植物生存', '四肢瘫', '偏瘫', '截瘫', '单肢瘫', '癫痫', '尿崩', '海绵窦', '脊髓', '肌力', '容貌毁损', '眼球萎缩', '鼻泪管', '内眦韧带', '听骨', '外耳道', '前庭', '青光眼', '虹膜', '穿通伤', '晶状体', '玻璃体', '视网膜', '气管', '支气管', '食管', '喉软骨', '甲状软骨', '声带', '甲状腺', '心脏', '心包', '纵隔', '肺破裂', '肺挫裂', '肺损伤', '肺脓肿', '脓胸', '乳糜胸', '肺', '胸主动脉', '胸导管', '膈肌', '腹腔积血', '腹腔出血', '腹膜后血肿', '腹膜后', '腹膜炎', '腹腔', '肠瘘', '尿瘘', '胃', '小肠', '大肠', '十二指肠', '结肠', '空肠', '回肠', '肠系膜', '肠', '胆囊', '胆道', '胆管', '胰腺', '胰', '输尿管', '大血管', '直肠', '肛管', '膀胱', '尿道', '子宫', '卵巢', '输卵管', '阴道', '会阴', '阴茎', '阴囊', '睾丸', '臂丛', '正中神经', '桡神经', '尺神经', '坐骨神经', '骶丛', '重要神经', '重要血管', '椎间盘', '骨骺', '骺板', '跖跗关节', '趾甲', '尾椎', '月骨', '咬伤', '休克', '脑疝', '枪弹')
_OTHER_SYNONYM_MAP = {'腹腔出血': ('腹腔积血', '腹膜后血肿'), '腹腔内出血': ('腹腔积血', '腹膜后血肿'), '腹腔积液': ('腹腔积血',), '腹腔穿刺': ('腹腔积血', '腹膜后血肿'), '腹穿': ('腹腔积血', '腹膜后血肿'), '腹部刺伤': ('腹腔积血', '全层破裂'), '腹壁刺伤': ('腹腔积血', '全层破裂'), '腹部外伤': ('腹腔积血',), '腹膜后出血': ('腹膜后血肿',), '剖腹探查': ('腹腔积血', '腹膜后血肿', '全层破裂'), '失血性休克': ('休克', '腹腔积血'), '肺裂伤': ('肺破裂', '肺损伤'), '肺挫裂伤': ('肺破裂', '肺损伤'), '肺修补': ('肺破裂', '肺损伤'), '胸腔闭式引流': ('肺破裂', '气胸', '血胸'), '胸部刺伤': ('肺破裂', '气胸', '血胸'), '胸壁刺伤': ('肺破裂', '气胸', '血胸'), '气血胸': ('血气胸', '气胸', '血胸'), '空肠': ('肠',), '回肠': ('肠',), '结肠': ('肠',), '十二指肠': ('肠',), '直肠': ('直肠', '肠')}
_CLINICAL_ALIASES = {'头皮': ('5.1', ('5.1:scalp_surface',)), '头皮血肿': ('5.1', ('5.1:scalp_surface',)), '头部': ('5.1', ('5.1:scalp_surface',)), '枕部': ('5.1', ('5.1:scalp_surface',)), '顶部': ('5.1', ('5.1:scalp_surface',)), '颞部': ('5.1', ('5.1:scalp_surface',)), '颅骨': ('5.1', ('5.1:skull_fracture',)), '颅底': ('5.1', ('5.1:skull_fracture',)), '额骨': ('5.1', ('5.1:skull_fracture',)), '顶骨': ('5.1', ('5.1:skull_fracture',)), '颞骨': ('5.1', ('5.1:skull_fracture',)), '枕骨': ('5.1', ('5.1:skull_fracture',)), '蝶骨': ('5.1', ('5.1:skull_fracture',)), '筛骨': ('5.1', ('5.1:skull_fracture',)), '颅脑': ('5.1', ('5.1:brain_intracranial', '5.1:skull_fracture')), '脑外伤': ('5.1', ('5.1:brain_intracranial', '5.1:skull_fracture')), '脑损伤': ('5.1', ('5.1:brain_intracranial',)), '颅内': ('5.1', ('5.1:brain_intracranial',)), '脑内': ('5.1', ('5.1:brain_intracranial',)), '脑实质': ('5.1', ('5.1:brain_intracranial',)), '脑干': ('5.1', ('5.1:brain_intracranial',)), '脑室': ('5.1', ('5.1:brain_intracranial',)), '脑叶': ('5.1', ('5.1:brain_intracranial',)), '小脑': ('5.1', ('5.1:brain_intracranial',)), '脑疝': ('5.1', ('5.1:brain_intracranial',)), '蛛网膜': ('5.1', ('5.1:brain_intracranial',)), '硬膜下': ('5.1', ('5.1:brain_intracranial',)), '硬膜外': ('5.1', ('5.1:brain_intracranial',)), '硬脑膜': ('5.1', ('5.1:brain_intracranial', '5.1:skull_fracture')), '脑挫': ('5.1', ('5.1:brain_intracranial',)), '脑出血': ('5.1', ('5.1:brain_intracranial',)), '颅内出血': ('5.1', ('5.1:brain_intracranial',)), '颅内血肿': ('5.1', ('5.1:brain_intracranial',)), '脑震荡': ('5.1', ('5.1:brain_intracranial',)), '脑水肿': ('5.1', ('5.1:brain_intracranial',)), '颅内积气': ('5.1', ('5.1:brain_intracranial',)), '脑脊液': ('5.1', ('5.1:skull_fracture', '5.1:brain_intracranial')), '眉弓': ('5.2', ('5.2:facial_wound_scar',)), '眉部': ('5.2', ('5.2:facial_wound_scar',)), '脸部': ('5.2', ('5.2:facial_wound_scar',)), '额部': ('5.2', ('5.2:facial_wound_scar',)), '前额': ('5.2', ('5.2:facial_wound_scar',)), '颜面': ('5.2', ('5.2:facial_wound_scar',)), '面颊': ('5.2', ('5.2:facial_wound_scar',)), '颊部': ('5.2', ('5.2:facial_wound_scar',)), '颏部': ('5.2', ('5.2:facial_wound_scar',)), '下巴': ('5.2', ('5.2:facial_wound_scar', '5.2:jaw_zygoma_bone')), '颧骨': ('5.2', ('5.2:jaw_zygoma_bone',)), '颧弓': ('5.2', ('5.2:jaw_zygoma_bone',)), '上颌': ('5.2', ('5.2:jaw_zygoma_bone', '5.2:nasal_fracture')), '下颌': ('5.2', ('5.2:jaw_zygoma_bone',)), '颌骨': ('5.2', ('5.2:jaw_zygoma_bone',)), '鼻骨': ('5.2', ('5.2:nasal_fracture',)), '鼻部': ('5.2', ('5.2:nasal_fracture', '5.2:facial_wound_scar')), '鼻腔': ('5.2', ('5.2:nasal_fracture',)), '鼻中隔': ('5.2', ('5.2:nasal_fracture',)), '眼眶': ('5.2', ('5.2:orbital_fracture',)), '眶壁': ('5.2', ('5.2:orbital_fracture',)), '眶外侧壁': ('5.2', ('5.2:orbital_fracture',)), '眶内壁': ('5.2', ('5.2:orbital_fracture',)), '眶下壁': ('5.2', ('5.2:orbital_fracture',)), '眶底': ('5.2', ('5.2:orbital_fracture',)), '眶顶': ('5.2', ('5.2:orbital_fracture',)), '眼睑': ('5.2', ('5.2:eyelid',)), '牙齿': ('5.2', ('5.2:dental',)), '牙折': ('5.2', ('5.2:dental',)), '牙冠': ('5.2', ('5.2:dental',)), '牙槽': ('5.2', ('5.2:dental',)), '牙龈': ('5.2', ('5.2:dental', '5.2:oral_lip_tongue')), '口唇': ('5.2', ('5.2:oral_lip_tongue', '5.2:facial_wound_scar')), '唇': ('5.2', ('5.2:oral_lip_tongue', '5.2:facial_wound_scar')), '口腔': ('5.2', ('5.2:oral_lip_tongue',)), '舌': ('5.2', ('5.2:oral_lip_tongue',)), '耳廓': ('5.2', ('5.2:ear',)), '鼓膜': ('5.3', ('5.3:eardrum',)), '听力': ('5.3', ('5.3:hearing',)), '听觉': ('5.3', ('5.3:hearing',)), '听阈': ('5.3', ('5.3:hearing',)), '耳聋': ('5.3', ('5.3:hearing',)), '耳鸣': ('5.3', ('5.3:hearing', '5.3:eardrum')), '耳部': ('5.3', ('5.3:eardrum', '5.3:hearing')), '外耳': ('5.3', ('5.3:eardrum',)), '中耳': ('5.3', ('5.3:eardrum', '5.3:hearing')), '内耳': ('5.3', ('5.3:hearing',)), '耳道': ('5.3', ('5.3:eardrum',)), '左眼': ('5.4', ('5.4:vision',)), '右眼': ('5.4', ('5.4:vision',)), '双眼': ('5.4', ('5.4:vision',)), '视物模糊': ('5.4', ('5.4:vision',)), '视力': ('5.4', ('5.4:vision',)), '视野': ('5.4', ('5.4:vision',)), '视觉': ('5.4', ('5.4:vision',)), '眼底': ('5.4', ('5.4:vision',)), '视神经': ('5.4', ('5.4:vision',)), '眼球': ('5.4', ('5.4:vision',)), '角膜': ('5.4', ('5.4:vision',)), '晶状体': ('5.4', ('5.4:vision',)), '玻璃体': ('5.4', ('5.4:vision',)), '视网膜': ('5.4', ('5.4:vision',)), '前房': ('5.4', ('5.4:vision',)), '颈部': ('5.5', ('5.5:neck_wound_scar',)), '颈前': ('5.5', ('5.5:neck_wound_scar',)), '颈侧': ('5.5', ('5.5:neck_wound_scar',)), '颈后': ('5.5', ('5.5:neck_wound_scar',)), '肋骨': ('5.6', ('5.6:rib_fracture',)), '肋软骨': ('5.6', ('5.6:rib_fracture',)), '肋间': ('5.6', ('5.6:rib_fracture',)), '胸骨': ('5.6', ('5.6:sternum_clavicle_scapula',)), '锁骨': ('5.6', ('5.6:sternum_clavicle_scapula',)), '肩胛骨': ('5.6', ('5.6:sternum_clavicle_scapula',)), '气胸': ('5.6', ('5.6:pneumothorax_hemothorax',)), '血胸': ('5.6', ('5.6:pneumothorax_hemothorax',)), '血气胸': ('5.6', ('5.6:pneumothorax_hemothorax',)), '气血胸': ('5.6', ('5.6:pneumothorax_hemothorax',)), '肺': ('5.6', ('5.6:pneumothorax_hemothorax',)), '胸腔积液': ('5.6', ('5.6:pneumothorax_hemothorax',)), '胸腔积血': ('5.6', ('5.6:pneumothorax_hemothorax',)), '胸膜': ('5.6', ('5.6:pneumothorax_hemothorax',)), '乳房': ('5.6', ('5.6:breast',)), '乳腺': ('5.6', ('5.6:breast',)), '肝': ('5.7', ('5.7:liver',)), '脾': ('5.7', ('5.7:spleen',)), '肾': ('5.7', ('5.7:kidney',)), '输尿管': ('5.7', ('5.7:kidney',)), '骨盆': ('5.8', ('5.8:pelvis_fracture',)), '髂骨': ('5.8', ('5.8:pelvis_fracture',)), '坐骨': ('5.8', ('5.8:pelvis_fracture',)), '耻骨': ('5.8', ('5.8:pelvis_fracture',)), '骶骨': ('5.8', ('5.8:pelvis_fracture',)), '尾骨': ('5.8', ('5.8:pelvis_fracture',)), '髋臼': ('5.8', ('5.8:pelvis_fracture',)), '早产': ('5.8', ('5.8:pregnancy',)), '死胎': ('5.8', ('5.8:pregnancy',)), '胎盘': ('5.8', ('5.8:pregnancy',)), '流产': ('5.8', ('5.8:pregnancy',)), '妊娠': ('5.8', ('5.8:pregnancy',)), '脊柱': ('5.9', ('5.9:spine_fracture',)), '脊椎': ('5.9', ('5.9:spine_fracture',)), '颈椎': ('5.9', ('5.9:spine_fracture',)), '胸椎': ('5.9', ('5.9:spine_fracture',)), '腰椎': ('5.9', ('5.9:spine_fracture',)), '骶椎': ('5.9', ('5.9:spine_fracture',)), '尾椎': ('5.9', ('5.9:spine_fracture',)), '椎体': ('5.9', ('5.9:spine_fracture',)), '椎弓': ('5.9', ('5.9:spine_fracture',)), '横突': ('5.9', ('5.9:spine_fracture',)), '棘突': ('5.9', ('5.9:spine_fracture',)), '椎间盘': ('5.9', ('5.9:spine_fracture',)), '寰椎': ('5.9', ('5.9:spine_fracture',)), '枢椎': ('5.9', ('5.9:spine_fracture',)), '齿状突': ('5.9', ('5.9:spine_fracture',)), '肱骨': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '尺骨': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '桡骨': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '鹰嘴': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '股骨': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '粗隆': ('5.9', ('5.9:limb_fracture',)), '转子': ('5.9', ('5.9:limb_fracture',)), '髌骨': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '胫骨': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '腓骨': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '上臂': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '前臂': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '大腿': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '小腿': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '胳膊': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '踝': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '脚踝': ('5.9', ('5.9:limb_fracture', '5.9:joint_ligament')), '肩': ('5.9', ('5.9:joint_ligament', '5.9:limb_fracture')), '肘': ('5.9', ('5.9:joint_ligament', '5.9:limb_fracture')), '髋': ('5.9', ('5.9:joint_ligament', '5.9:limb_fracture')), '膝': ('5.9', ('5.9:joint_ligament', '5.9:limb_fracture')), '半月板': ('5.9', ('5.9:joint_ligament',)), '交叉韧带': ('5.9', ('5.9:joint_ligament',)), '侧副韧带': ('5.9', ('5.9:joint_ligament',)), '韧带': ('5.9', ('5.9:joint_ligament',)), '跟腱': ('5.9', ('5.9:joint_ligament',)), '肩袖': ('5.9', ('5.9:joint_ligament',)), '骨髓水肿': ('5.9', ('5.9:bone_contusion',)), '骨挫伤': ('5.9', ('5.9:bone_contusion',)), '跟骨': ('5.9', ('5.9:foot_fracture', '5.9:joint_ligament')), '距骨': ('5.9', ('5.9:foot_fracture', '5.9:joint_ligament')), '跖骨': ('5.9', ('5.9:foot_fracture',)), '趾骨': ('5.9', ('5.9:foot_fracture',)), '跗骨': ('5.9', ('5.9:foot_fracture',)), '骰骨': ('5.9', ('5.9:foot_fracture',)), '楔骨': ('5.9', ('5.9:foot_fracture',)), '足舟骨': ('5.9', ('5.9:foot_fracture',)), '足部': ('5.9', ('5.9:foot_fracture', '5.9:joint_ligament')), '足背': ('5.9', ('5.9:foot_fracture', '5.9:joint_ligament')), '脚': ('5.9', ('5.9:foot_fracture', '5.9:joint_ligament')), '脚背': ('5.9', ('5.9:foot_fracture', '5.9:joint_ligament')), '脚掌': ('5.9', ('5.9:foot_fracture', '5.9:joint_ligament')), '脚趾': ('5.9', ('5.9:foot_fracture',)), '腕骨': ('5.10', ('5.10:hand_fracture',)), '舟骨': ('5.10', ('5.10:hand_fracture',)), '掌骨': ('5.10', ('5.10:hand_fracture',)), '指骨': ('5.10', ('5.10:hand_fracture', '5.10:finger_amputation_function')), '手腕': ('5.10', ('5.10:hand_fracture',)), '腕部': ('5.10', ('5.10:hand_fracture',)), '腕关节': ('5.10', ('5.10:hand_fracture',)), '手指': ('5.10', ('5.10:hand_fracture', '5.10:hand_wound_scar', '5.10:finger_amputation_function')), '拇指': ('5.10', ('5.10:hand_fracture', '5.10:hand_wound_scar', '5.10:finger_amputation_function')), '食指': ('5.10', ('5.10:hand_fracture', '5.10:hand_wound_scar', '5.10:finger_amputation_function')), '中指': ('5.10', ('5.10:hand_fracture', '5.10:hand_wound_scar', '5.10:finger_amputation_function')), '无名指': ('5.10', ('5.10:hand_fracture', '5.10:hand_wound_scar', '5.10:finger_amputation_function')), '小指': ('5.10', ('5.10:hand_fracture', '5.10:hand_wound_scar', '5.10:finger_amputation_function')), '手掌': ('5.10', ('5.10:hand_wound_scar', '5.10:hand_surface', '5.10:hand_fracture')), '手背': ('5.10', ('5.10:hand_wound_scar', '5.10:hand_surface', '5.10:hand_fracture')), '手部': ('5.10', ('5.10:hand_wound_scar', '5.10:hand_surface', '5.10:hand_fracture')), '断指': ('5.10', ('5.10:finger_amputation_function',)), '烧伤': ('5.12', ('5.12:burn',)), '烫伤': ('5.12', ('5.12:burn',)), '烧烫伤': ('5.12', ('5.12:burn',)), '冻伤': ('5.12', ('5.12:burn',)), '撕脱性骨折': ('5.12', ('5.12:avulsion_cortex',)), '撕脱骨折': ('5.12', ('5.12:avulsion_cortex',)), '骨皮质': ('5.12', ('5.12:avulsion_cortex',)), '异物': ('5.12', ('5.12:foreign_body',))}
_EXTRA_FAMILY_HINTS = {'腕关节': ('5.9:joint_ligament',), '腕部': ('5.9:joint_ligament',), '手腕': ('5.9:joint_ligament',)}
_HEAVY_STATEMENT_CUES = (('5.1', ('脑挫', '脑裂伤', '颅内出血', '颅内血肿', '硬膜下', '硬膜外', '硬脑膜', '蛛网膜下腔', '颅骨骨折', '颅底骨折', '脑疝', '颅内积气', '脑脊液', '脊髓', '颅脑外伤', '脑外伤', '脑损伤')), ('5.6', ('肺破裂', '肺裂伤', '肺挫裂伤', '肺挫伤', '肺修补', '气胸', '血胸', '血气胸', '气血胸', '胸腔闭式引流', '胸部刺伤', '胸壁刺伤', '心脏破裂', '心包破裂', '纵隔血肿', '纵隔气肿', '支气管破裂', '胸腔积血')), ('5.7', ('腹腔积血', '腹腔出血', '腹腔内出血', '腹膜后血肿', '腹膜后出血', '剖腹探查', '腹腔穿刺', '腹穿', '腹部刺伤', '腹壁刺伤', '弥漫性腹膜炎', '失血性休克', '肝破裂', '脾破裂', '肾破裂', '胰破裂', '胃破裂', '肠破裂', '肠穿孔', '胆囊破裂')), ('5.8', ('膀胱破裂', '尿道破裂', '直肠破裂', '子宫破裂', '卵巢破裂', '骨盆骨折')))

def _sha256(data):
    return hashlib.sha256(data).hexdigest()

def normalize_chapter(ch):
    m = re.fullmatch('5\\.(1[0-2]|[1-9])(?:\\..*)?', str(ch).strip())
    return '5.' + m.group(1) if m else None

def _chapter_order(chapters):
    return sorted(chapters, key=lambda c: int(c.split('.')[1]))

def load_catalog(standard_path, atomic_path, atomic_sha256):
    if not isinstance(atomic_sha256, str) or not re.fullmatch('[0-9a-f]{64}', atomic_sha256):
        raise ValueError('atomic_sha256 must be a pinned lowercase SHA-256')
    standard_raw = Path(standard_path).read_bytes()
    if _sha256(standard_raw) != STANDARD_FILE_HASH:
        raise ValueError('standard hash mismatch')
    atomic_raw = Path(atomic_path).read_bytes()
    if _sha256(atomic_raw) != atomic_sha256:
        raise ValueError('atomic hash mismatch')
    standard = json.loads(standard_raw)
    table = json.loads(atomic_raw)
    (clauses, principles) = (standard.get('clauses'), standard.get('principles'))
    if not isinstance(clauses, list) or len(clauses) != 390 or (not isinstance(principles, list)) or (len(principles) != 31):
        raise ValueError('unexpected standard count')
    originals = {c['id']: c for c in clauses}
    if len(originals) != 390:
        raise ValueError('duplicate standard clause')
    if not isinstance(table, dict) or not isinstance(table.get('metadata'), dict) or table['metadata'].get('source_sha256') != EXPECTED:
        raise ValueError('atomic source hash mismatch')
    if table.get('clauses') != clauses or table.get('general_provisions') != principles:
        raise ValueError('atomic copy of original standard differs')
    atoms = table.get('atoms')
    if not isinstance(atoms, list) or not atoms:
        raise ValueError('missing atomic items')
    corpus = '\n'.join((c['text'] for c in clauses))
    (seen, by_clause) = (set(), defaultdict(list))
    required = {'sub_id', 'clause_id', 'chapter', 'grade', 'text', 'original_text', 'prefix_completed', 'family', 'keywords'}
    for atom in atoms:
        if not isinstance(atom, dict) or not required.issubset(atom):
            raise ValueError('missing atomic fields')
        (cid, sid) = (atom['clause_id'], atom['sub_id'])
        if not isinstance(cid, str) or cid not in originals or (not isinstance(sid, str)) or (not re.fullmatch(re.escape(cid) + '#[1-9][0-9]*', sid)):
            raise ValueError('invalid sub_id or clause_id')
        if sid in seen:
            raise ValueError('duplicate sub_id')
        seen.add(sid)
        original = originals[cid]
        chapter = normalize_chapter(cid)
        if atom['chapter'] != chapter or atom['grade'] != original['grade'] or atom['grade'] not in GRADES or (atom['original_text'] != original['text']):
            raise ValueError('atomic original/chapter/grade mismatch')
        if not isinstance(atom['text'], str) or not atom['text'].strip() or type(atom['prefix_completed']) is not bool:
            raise ValueError('invalid atomic text or prefix flag')
        if not isinstance(atom['family'], str) or not atom['family'].startswith(chapter + ':') or len(atom['family']) == len(chapter) + 1:
            raise ValueError('invalid family')
        words = atom['keywords']
        if not isinstance(words, list) or any((not isinstance(w, str) or not w or w not in corpus for w in words)):
            raise ValueError('invalid or non-standard keyword')
        by_clause[cid].append(atom)
    if set(by_clause) != set(originals):
        raise ValueError('atomic coverage mismatch')
    for (cid, items) in by_clause.items():
        expected_ids = {cid + '#' + str(i) for i in range(1, len(items) + 1)}
        if {a['sub_id'] for a in items} != expected_ids:
            raise ValueError('non-consecutive sub_ids')
        if '；' in originals[cid]['text'] and len(items) < 2:
            raise ValueError('unsplit semicolon clause')
    if sum(('；' in c['text'] for c in clauses)) != 77:
        raise ValueError('unexpected semicolon clause count')
    return {'standard': standard, 'atoms': atoms, 'principles': principles, 'standard_sha256': STANDARD_FILE_HASH, 'atomic_sha256': atomic_sha256, '_corpus': corpus}

def _text_values(value):
    if isinstance(value, str):
        yield value
    elif isinstance(value, (list, tuple)):
        for item in value:
            yield from _text_values(item)
    elif isinstance(value, dict):
        for item in value.values():
            yield from _text_values(item)
_NEGATIVE = re.compile('未见|未发现|未查见|未触及|未检出|未显示|未提示|无(?!名指)|否认|(?<!不)(?<!能)(?<!未)排除|阴性|[（(]\\s*[-－−]\\s*[）)]')
_FRAGMENT = re.compile('但是|然而|但|并且|同时|[，,。；;！!？?\\n]')
_EXCEPTION_PAREN = re.compile('（[^（）]*(?:除外|不含|除去)[^（）]*）|\\([^()]*(?:除外|不含|除去)[^()]*\\)')

def _positive_text(value):
    kept = []
    omitted = 0
    for text in _text_values(value):
        for fragment in _FRAGMENT.split(text):
            if not fragment.strip():
                continue
            if _NEGATIVE.search(fragment):
                omitted += 1
            else:
                kept.append(fragment)
    return ('\n'.join(kept), omitted)

def _injury_text(injury):
    (kept, omitted) = ([], 0)
    for field in ('site', 'finding', 'side'):
        (text, count) = _positive_text(injury.get(field))
        if text:
            kept.append(text)
        omitted += count
    return ('\n'.join(kept), omitted)

def _clean_atom_text(atom):
    return _EXCEPTION_PAREN.sub('', atom['text'])

def _positive_keyword(atom, word):
    return word in _clean_atom_text(atom)

def format_clause(atom):
    return '[%s | %s] %s' % (atom['sub_id'], atom['grade'], ' '.join(atom['text'].split()))

def format_clauses(atoms):
    return '\n'.join((format_clause(atom) for atom in atoms))

def retrieve(catalog, index, statement, budget=45, scan_full=False):
    if not isinstance(index, dict) or not isinstance(statement, str):
        raise ValueError('index must be an object and statement a string')
    injuries = index.get('injuries', [])
    if not isinstance(injuries, list):
        raise ValueError('injuries must be a list')
    raw_chapters = index.get('chapters', [])
    if not isinstance(raw_chapters, list):
        raise ValueError('chapters must be a list')
    model_order = list(dict.fromkeys((ch for item in raw_chapters if (ch := normalize_chapter(item)))))
    model_chapters = set(model_order)
    retained_model = set(model_order if len(model_order) <= 5 else model_order[:3])
    if not isinstance(budget, int) or isinstance(budget, bool) or budget < 1:
        raise ValueError('budget must be a positive integer')
    atoms = catalog['atoms']
    active = [i for i in injuries if isinstance(i, dict) and str(i.get('certainty', '')).strip().lower() not in ('excluded', 'history_old')]
    family_atoms = defaultdict(list)
    for atom in atoms:
        family_atoms[atom['family']].append(atom)

    def scan(text, site=''):
        (chapters, matches) = (set(), [])
        for (chapter, terms) in _ANATOMY:
            for term in terms:
                if term in text:
                    chapters.add(chapter)
                    matches.append({'term': term, 'chapter': chapter})
        for (term, (chapter, _)) in _CLINICAL_ALIASES.items():
            if term in text:
                chapters.add(chapter)
                matches.append({'term': term, 'chapter': chapter})
        if '眼' in site and (not any((term in site for term in ('眼眶', '眶', '眼睑')))):
            chapters.add('5.4')
            matches.append({'term': '眼', 'chapter': '5.4'})
        if '手' in site.replace('手术', ''):
            chapters.add('5.10')
            matches.append({'term': '手', 'chapter': '5.10'})
        if '指' in site and '足' not in site and ('脚' not in site):
            chapters.add('5.10')
            matches.append({'term': '指', 'chapter': '5.10'})
        if site.startswith('足'):
            chapters.add('5.9')
            matches.append({'term': '足', 'chapter': '5.9'})
        if site.startswith('头'):
            chapters.add('5.1')
            matches.append({'term': '头', 'chapter': '5.1'})
        surface = [term for term in SURFACE_INPUT_TERMS if term in text]
        if surface:
            chapters.add('5.11')
        return (chapters, matches, surface)
    scans = []
    omitted_fragments = 0
    for item in active:
        (text, count) = _injury_text(item)
        omitted_fragments += count
        (site, _) = _positive_text(item.get('site'))
        scans.append((text, *scan(text, site)))
    found_active = any((chapters for (_, chapters, _, _) in scans))
    if found_active:
        source = 'active_injuries'
        # Extraction may omit a second injury. Scan the complete source for
        # additional candidate chapters; applicability is checked by the model.
        if scan_full:
            (text, count) = _positive_text(statement)
            omitted_fragments += count
            if text:
                scans.append((text, *scan(text)))
    else:
        source = 'statement_fallback'
        for item in active:
            (text, count) = _positive_text(item.get('quote'))
            omitted_fragments += count
            if text:
                scans.append((text, *scan(text)))
        (fallback_text, count) = _positive_text(statement)
        omitted_fragments += count
        if fallback_text:
            scans.append((fallback_text, *scan(fallback_text)))
    (pos_stmt, _) = _positive_text(statement)
    heavy_hits = []
    heavy_chapters = set()
    for (h_ch, h_terms) in _HEAVY_STATEMENT_CUES:
        matched_h = [t for t in h_terms if t in pos_stmt]
        if matched_h:
            heavy_chapters.add(h_ch)
            heavy_hits.extend(matched_h)
    if heavy_hits:
        heavy_text = '\n'.join(heavy_hits)
        scans.append((heavy_text, heavy_chapters, [{'term': t, 'chapter': c} for (c, ts) in _HEAVY_STATEMENT_CUES for t in ts if t in heavy_hits], []))
    anatomical_chapters = set().union(*(s[1] for s in scans)) if scans else set()
    chapters = anatomical_chapters | retained_model
    empty = not chapters
    if empty:
        chapters = {'5.11'}
    matches = [m for (_, _, ms, _) in scans for m in ms]
    selected_families = set()
    selected_other_clauses = set()
    family_matches = []
    model_only_chapters = retained_model - anatomical_chapters
    for (text, local_chapters, local_matches, surfaces) in scans:
        syn_targets = set()
        for (src_term, targets) in _OTHER_SYNONYM_MAP.items():
            if src_term in text:
                syn_targets.update(targets)
        family_chapters = local_chapters - {'5.11'} | model_only_chapters
        if not local_chapters - {'5.11'} and surfaces:
            family_chapters = chapters - {'5.11'}
        for chapter in family_chapters | local_chapters & {'5.11'}:
            for (family, items) in family_atoms.items():
                if items[0]['chapter'] != chapter:
                    continue
                if family.endswith(':other'):
                    for atom in items:
                        clean = _clean_atom_text(atom)
                        hits = {w for w in atom['keywords'] if len(w) > 1 and w not in _GENERIC and (w in text) and (w in clean)}
                        hits.update((cue for cue in _OTHER_TEXT_CUES if cue in text and cue in clean))
                        hits.update((tgt for tgt in syn_targets if tgt in clean))
                        if hits:
                            selected_other_clauses.add(atom['clause_id'])
                            family_matches.append({'family': family, 'terms': sorted(hits)})
                    continue
                words = {w for atom in items for w in atom['keywords'] if _positive_keyword(atom, w)}
                hits = {w for w in words if len(w) > 1 and w in text and (w not in _GENERIC)}
                hits.update((term for (term, (alias_chapter, families)) in _CLINICAL_ALIASES.items() if alias_chapter == chapter and family in families and (term in text)))
                hits.update((term for (term, families) in _EXTRA_FAMILY_HINTS.items() if family in families and term in text))
                if family == '5.4:vision' and any((m['term'] == '眼' and m['chapter'] == '5.4' for m in local_matches)):
                    hits.add('眼')
                if family == '5.9:limb_wound_scar' and '5.9' in local_chapters and any((s in _WOUND_SCAR_TERMS for s in surfaces)):
                    hits.update((s for s in surfaces if s in _WOUND_SCAR_TERMS))
                if chapter == '5.11':
                    terms = {word for surface in surfaces for word in _SURFACE_RELATIONS[surface]}
                    hits.update((w for w in terms if any((w in atom['text'] or w in atom['keywords'] for atom in items))))
                if hits:
                    selected_families.add(family)
                    family_matches.append({'family': family, 'terms': sorted(hits, key=lambda w: (-len(w), w))})
    fallback_chapters = {ch for ch in anatomical_chapters or chapters if not any((a['chapter'] == ch and (a['family'] in selected_families or a['clause_id'] in selected_other_clauses) and (a['grade'] != '轻微伤') for a in atoms))}
    if empty:
        fallback_chapters.discard('5.11')
    selected = [a for a in atoms if a['chapter'] in chapters and (a['family'] in selected_families or a['grade'] == '轻微伤' or a['chapter'] in fallback_chapters or (a['clause_id'] in selected_other_clauses) or (empty and a['chapter'] == '5.11' and (a['grade'] in ('轻伤一级', '轻伤二级'))))]
    sub_ids = [a['sub_id'] for a in selected]
    clause_ids = list(dict.fromkeys((a['clause_id'] for a in selected)))
    lines = [format_clause(a) for a in selected]
    return {'candidate_chapters': _chapter_order(chapters), 'chapters_call1': _chapter_order(model_chapters), 'chapters_anatomy': _chapter_order(anatomical_chapters), 'candidate_sub_ids': sub_ids, 'candidate_clause_ids': clause_ids, 'candidate_count': len(selected), 'candidate_sub_count': len(selected), 'candidate_clause_count': len(clause_ids), 'candidate_budget': budget, 'budget_exceeded': len(selected) > budget, 'clauses': selected, 'clause_lines': lines, 'clauses_text': '\n'.join(lines), 'principles': catalog['principles'], 'selection_principles': PRINCIPLES, 'anatomy_source': source, 'anatomy_matches': matches, 'active_injury_count': len(active), 'empty_fallback_5_11': empty, 'negative_fragments_omitted': omitted_fragments, 'matched_families': sorted(selected_families), 'family_matches': family_matches, 'fallback_chapters': _chapter_order(fallback_chapters), 'standard_sha256': catalog['standard_sha256'], 'atomic_sha256': catalog['atomic_sha256']}
