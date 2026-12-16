# SPDX-License-Identifier: GPL-3.0-or-later
"""生成 openime_extra.dict.yaml：一套人工挑过的补充词集。

词是我按「打字时真会用、而 Rime 自带词库常常没有」挑的：口语搭配、四字短语、
办公与技术常说的那几句、生活场景里的固定说法。拼音用 pypinyin 整词注音，
已经存在于 pinyin_simp 的词直接跳过，不制造重复。

用法：
    python Addons/tools/make_lexicon.py            # 写出 rime-data/openime_extra.dict.yaml
    python Addons/tools/make_lexicon.py --stats    # 只看会写多少条
"""
from __future__ import annotations

import argparse
import pathlib
import sys

REPO = pathlib.Path(__file__).resolve().parents[2]
RIME = REPO / "resources" / "rime" / "runtime" / "rime-data"
TARGET = RIME / "openime_extra.dict.yaml"
BASE = RIME / "pinyin_simp.dict.yaml"

WORDS = """
你先别急 这事儿 那挺好的 我先走了 你说呢 随便你 不着急 差不多 等一下 马上到
我知道了 我怎么知道 你说得对 有道理 不一定 说实话 说真的 讲道理 反正吧 就这样吧
那就这样 先这样 回头再说 待会儿聊 有空再说 忙完了 干完了 弄好了 搞定了 弄完了
有点烦 别急 稳住 多谢 麻烦了 辛苦了 没事儿 别客气 好说 不敢当
我请客 一起吃饭 改天吧 下次一定 有点忙 在忙 稍后回复 稍等 马上好 稍等一下
收到 好的收到 明白了 了解了 知道了 记下了 我看看 我看一下 帮我看看 帮我看下
发个文件 传一下 下载一下 上传一下 打开一下 关掉 关一下 重启一下 刷新一下 清理一下
会议纪要 需求文档 排期 上线 灰度 回滚 联调 提测 验收 复盘
对齐一下 拉个群 同步一下 走流程 走审批 周报 月报 季度目标 绩效 转正
试用期 离职流程 交接文档 报价单 合同条款 报销单 出差申请 请假单 打卡 加班
服务器 数据库 接口 联调环境 部署 容器 集群 缓存 索引 消息队列
前端 后端 全栈 算法 模型 推理 训练 数据集 向量库 大模型 提示词 微调
蒸馏 量化 显存 显卡 算子 编译 链接 静态库 动态库 注册表 剪贴板
线程 进程 内存泄漏 死循环 断点 单步 反汇编 符号表 调用栈 堆栈 崩溃日志
灰度发布 压测 限流 熔断 降级 监控 告警 日志 埋点 灰度流量
外卖 快递柜 取件码 停车费 加油 洗车 健身房 理发 挂号 复诊
体检报告 医保 公积金 社保 房贷 房租 水电费 物业费 搬家 装修 二手房
一步一步 顺其自然 量力而行 按部就班 事不过三 说干就干 一目了然 一五一十
有条不紊 心里有数 手到擒来 头一回 下一次 一会儿 有可能 说不定 顺便问一句
顺便说一下 有件事 顺便 话说回来 换句话说 反过来说 也就是说 总之 总而言之
总的来说 说白了 通俗点说 严格来说 大致上 基本上 绝大多数 一小部分 大部分
早上好 晚上好 晚安 明天见 回头见 再见 拜拜 幸会 久仰 贵姓
不太清楚 不太确定 应该是 好像 大概 也许 快好了 差一点 差不多好了 快到了
你方便吗 方便的话 什么时候 在哪儿 多少钱 怎么弄 为什么 咋回事 怎么回事 怎么样
要不要 行不行 能不能 可不可以 会不会 是不是 有没有 对不对 好不好 累不累
别忘了 记得 注意安全 慢点 小心点 别着急 别担心 放心吧 放心 交给我
我来弄 我来处理 我改一下 我加一下 我补上 我删掉 我重写 我确认下 我问问 我查查
先这样吧 那就先这样 后面再说 具体再说 看情况 到时候看 随你 都行 无所谓 都行吧
""".split()

WORDS2 = """
你先忙着 我这边弄完再说 这件事我来跟 你先看一下 我回头跟你确认 有消息了告诉你
这个我来改 那个我处理一下 我大概明天能弄好 今天来不及了 明天早上给你 下周再说
你什么时候方便 我这边随时可以 时间你定 地点你定 都听你的 你说了算 我没意见
这周末有安排吗 一起吃个饭 我请你 我来接你 到了给我发消息 路上小心 注意安全
先别急着下结论 我想想再说 让我考虑一下 我这边商量一下 我需要跟人确认下
这个方案可以 这个思路不错 我觉得还行 我不太同意 我有不同看法 换个思路
先把眼前的事做完 一个一个来 别一次改太多 先跑通再说 先能用再优化 慢慢来
看日志了没 复现了吗 本地能跑吗 线上有问题吗 是不是配置问题 环境有问题
打包了吗 发版了吗 分支切一下 代码提了吗 评审过了吗 合并一下 冲突解一下
先把需求写清楚 这个不算需求 边界情况想了吗 异常怎么处理 兜底方案有吗
数据准吗 口径一致吗 这个统计怎么算的 再核对一遍 感觉对不上 差在哪儿
会议改到几点 会还在开吗 我晚点进 你先讲 我这边听得到 声音有点小 屏幕共享一下
帮我订个会议室 顺便订个饭 报销怎么走 发票抬头写什么 走哪个流程 找谁签字
手机没电了 信号不好 刚看到消息 抱歉回晚了 刚才在忙 现在方便说 你说
我这边网络有点卡 稍等我一下 我重新连一下 刚才断线了 我重进一下
这个东西怎么用 说明书在哪儿 有没有教程 你先看文档 我发你链接 群里发了
别熬夜了 早点睡 记得吃饭 多喝水 注意身体 有空聚聚 好久不见 最近怎么样
这件事不太好办 有点麻烦 不太好说 不好判断 得看情况 取决于具体情况
先说结论 结论是什么 依据是什么 数据来源呢 有例子吗 举个例子
"""

EXTRA = """
网络流行 直播带货 短视频 弹幕 梗图 表情包 二创 同人 出圈 破圈
赛博朋克 元宇宙 虚拟人 数字孪生 边缘计算 端侧推理 模型压缩 知识蒸馏 提示工程 检索增强
多模态 对齐训练 教师模型 学生模型 采样温度 上下文窗口 长文本 幻觉 越狱提示 对齐偏差
""".split()


AI_WORDS = """
大模型 大语言模型 语言模型 基础模型 通用模型 开源模型 闭源模型 垂直模型 领域模型 小模型
参数模型 参数量 模型权重 权重文件 模型蒸馏 知识蒸馏 模型压缩 模型量化 量化精度 混合精度
提示词 提示工程 提示模板 系统提示 少样本 零样本 思维链 推理链 思维树 自我一致性
上下文 上下文窗口 长上下文 上下文长度 会话历史 多轮对话 流式输出 生成式 生成式模型
微调 指令微调 监督微调 对齐 偏好对齐 人类反馈 强化学习 奖励模型 教师模型 学生模型
推理 推理服务 推理加速 端侧推理 批处理 吞吐 延迟 显存 显卡 显存占用 部署 私有化部署
多模态 向量 词向量 嵌入 向量数据库 语义检索 混合检索 重排序 召回 知识库 知识图谱
检索增强 智能体 工具调用 函数调用 自动规划 代码生成 自动补全 语音识别 语音合成
机器翻译 文生图 文生视频 扩散模型 图像识别 目标检测 语义分割 特征提取
神经网络 深度学习 卷积 循环神经网络 变换器 注意力 自注意力 前馈网络 激活函数
损失函数 梯度下降 反向传播 优化器 学习率 归一化 早停 正则化 过拟合 欠拟合 泛化能力
分词 分词器 词表 语料 数据集 训练集 验证集 测试集 标注数据 数据清洗 数据增强
评测 评测集 基准测试 榜单 排行榜 指标 准确率 召回率 困惑度 幻觉 越狱提示
令牌 上下文注入 采样温度 束搜索 拒绝采样 温度参数 结构化输出 文档解析 段落切分
蒸馏 模型蒸馏 聊天机器人 智能助理 语音助手 大模型应用 模型幻觉 推理成本 上下文长度限制
""".split()

# pypinyin 猜不准的几个多音字（长/重/调），手工钉死；不加会更糟——
# 长上下文写成 zhang、重排序写成 zhong，用户按 chang/chong 打不出来。
PINYIN_FIX = {
    "微调": "wei tiao",
    "长上下文": "chang shang xia wen",
    "长文本": "chang wen ben",
    "长对话": "chang dui hua",
    "重排序": "chong pai xu",
    "重排": "chong pai",
    "角色": "jue se",
    "便宜": "pian yi",
    "行业": "hang ye",
    "长大": "zhang da",
    "处理": "chu li",
    "差不多": "cha bu duo",
    "参与": "can yu",
    "供应": "gong ying",
    "应付": "ying fu",
    "音乐": "yin yue",
    "快乐": "kuai le",
    "效率": "xiao lv",
    "首都": "shou du",
    "重复": "chong fu",
    "弹窗": "tan chuang",
    "校验": "jiao yan",
    "偿还": "chang huan",
    "差价": "cha jia",
    "调解书": "tiao jie shu",
    "资产负债表": "zi chan fu zhai biao",
}


TECH_WORDS = """
变量 常量 函数 参数 返回值 循环 递归 异常 断言 指针 引用 数组 链表 哈希表 二叉树 堆栈 队列
线程 进程 协程 死锁 编译 链接 静态库 动态库 依赖 版本 提交 分支 合并 冲突 回滚 构建 缓存
序列化 反序列化 接口 抽象 继承 多态 泛型 模板 命名空间 内存泄漏 垃圾回收 调试 断点 日志
单元测试 集成测试 压力测试 重构 注释 代码审查 设计模式 单例 工厂方法 观察者 适配器
微服务 容器 镜像 集群 负载均衡 灰度发布 监控 告警 限流 熔断 数据库 索引 事务 主键 外键
联表查询 分库分表 缓存穿透 消息队列 定时任务 接口文档 请求头 响应码 跨域 反向代理
域名解析 证书 加密 解密 签名 令牌 权限 会话 单点登录 组件 状态管理 路由 样式 布局
响应式 动画 交互 表单 校验 弹窗 列表 分页 骨架屏 加载中 空状态 主题 图标 字体 间距
栅格 无障碍 命令行 终端 脚本 环境变量 配置文件 日志文件 打包 安装包 热更新 兼容性
内存占用 性能优化 并发 吞吐量 可用性 可维护性 技术选型 需求分析 方案设计 风险评估
""".split()

MED_WORDS = """
门诊 急诊 挂号 病历 主诉 查房 会诊 手术 麻醉 输液 抗生素 血压 血糖 血脂 心电图 彩超
核磁共振 病理 化验 血常规 尿常规 肝功能 肾功能 处方 剂量 副作用 过敏 感染 炎症 康复
复诊 转诊 体检 疫苗 糖尿病 高血压 冠心病 脑梗 肿瘤 化疗 放疗 免疫力 症状 头晕 乏力
咳嗽 发热 腹痛 恶心 失眠 心悸 溃烂 骨折 扭伤 缝合 拆线 留置针 静脉 动脉 白细胞 红细胞
血小板 血红蛋白 转氨酶 肌酐 尿酸 甲状腺 内分泌 消化内科 呼吸内科 神经内科 心内科 骨科
儿科 妇产科 皮肤科 眼科 耳鼻喉科 口腔科 精神科
""".split()

LEGAL_WORDS = """
合同 条款 违约 赔偿 仲裁 诉讼 起诉 答辩 判决 证据 证人 律师 代理 授权 委托 保密协议
竞业限制 知识产权 商标 专利 著作权 侵权 免责 责任 履行 解除 争议 管辖 强制执行 公证
备案 合规 审计 承诺书 委托书 授权书 意向书 补充协议 签署 盖章 生效 失效 期满 续签
连带责任 违约责任 不可抗力 履约保证金 诉讼时效 一审 二审 再审 调解书 判决书 裁定
""".split()

FIN_WORDS = """
收入 支出 成本 利润 毛利 净利 现金流 资产 负债 所有者权益 应收 应付 预付 折旧 摊销 计提
凭证 科目 借贷 对账 报销 发票 税号 增值税 所得税 附加税 汇算清缴 预算 决算 审计报告
财报 毛利率 周转率 资产负债率 流动比率 利息 本金 还款 分期 逾期 征信 信用卡 借记卡
理财 基金 债券 股票 分红 股息 估值 融资 投资 回报 风险 杠杆 对冲 记账 流水 余额 对账单
""".split()

WORK_WORDS = """
周报 日报 月报 复盘 对齐 同步 拉齐 落地 闭环 拆解 排期 里程碑 交付 验收 需求评审
技术方案 立项 结项 绩效考核 晋升 转正 加班 请假 调休 出差 报销单 会议纪要 待办事项
优先级 上线 灰度 回归测试 发布窗口 值班 排班 交接 例会 站会 一对一 季度目标 年度规划
招聘 面试 背调 入职 离职 试用期 团队建设 汇报材料 数据看板
""".split()

EDU_WORDS = """
教材 课件 教案 备课 课堂 作业 考试 期末 期初 学分 绩点 保研 考研 复试 导师 论文 答辩
开题 参考文献 实验报告 实习 校招 社招 简历 笔试 笔试成绩 选择题 填空题 论述题 大题
知识点 复习 预习 笔记 错题 模拟考 分数线 录取 调剂 奖学金 助学金 宿舍 食堂 图书馆 自习室
""".split()

LIFE_WORDS = """
优惠券 满减 包邮 退货 换货 退款 客服 物流 快递 签收 评价 晒单 购物车 结算 下单 库存
缺货 补货 会员卡 积分 折扣 秒杀 预售 定金 尾款 尾款支付 机票 酒店 民宿 行程 攻略 景点
门票 签证 护照 行李 登机 转机 落地签 打车 导航 自驾 高铁 动车 候车 检票 民宿预订
""".split()

GAME_WORDS = """
存档 关卡 通关 排位 匹配 开黑 上分 副本 掉落 装备 强化 公会 皮肤 抽卡 保底 充值 氪金
手感 帧率 外挂 战绩 组队 挂机 掉落率 血条 技能 冷却 连招 走位 打野 上单 中单 下路 辅助
""".split()

# 「帧」在写动画、做视频、调性能时天天用，原词典只给 857，排在真镇针阵震振珍枕之后。
# 单字权重见下面的 CHAR_WEIGHT，--merge 时直接写进主词典，排到「真」之后。
FRAME_WORDS = """
一帧 每帧 帧数 掉帧 丢帧 卡帧 插帧 补帧 逐帧 首帧 满帧 帧时间 帧间隔 帧缓冲 帧生成
第一帧 下一帧 上一帧 最后一帧 高帧率 低帧率 视频帧 动画帧 帧率低 帧率高 锁帧
""".split()

CHAR_WEIGHT = {"帧": 9500}

MOOD_WORDS = """
头大 心累 无语 崩溃 麻了 服了 顶不住 受不了 有点烦 太难了 好家伙 绝了 离谱 破防 摆烂
躺平 内卷 焦虑 烦躁 郁闷 开心 舒坦 踏实 靠谱 别扭 尴尬 上头 上瘾 破防了 说不上来
有点意思 不太行 还行吧 够用了 无所谓 随便吧 都行 看情况 再说吧 晚点聊 回头说
""".split()

IDIOM_WORDS = """
循序渐进 一针见血 举一反三 触类旁通 融会贯通 水到渠成 顺理成章 一举两得 事半功倍
事倍功半 有的放矢 对症下药 因地制宜 量力而行 按部就班 持之以恒 独辟蹊径 别出心裁
恰到好处 不谋而合 相辅相成 相得益彰 一脉相承 各行其是 见仁见智 各抒己见 言之有理
无独有偶 总而言之 顾名思义 显而易见 毋庸置疑 众所周知 从容不迫 有条不紊 井井有条
""".split()

BRAND_WORDS = """
微信 支付宝 淘宝 京东 拼多多 抖音 快手 小红书 知乎 微博 哔哩哔哩 豆瓣 网易云 美团 饿了么
高德地图 百度地图 滴滴出行 携程 飞书 钉钉 企业微信 石墨文档 腾讯会议 百度网盘 阿里云
腾讯云 金山文档 讯飞输入法 搜狗输入法 微软输入法
""".split()

DOMAIN_WORDS = (TECH_WORDS + MED_WORDS + LEGAL_WORDS + FIN_WORDS + WORK_WORDS + EDU_WORDS + LIFE_WORDS
                + GAME_WORDS + MOOD_WORDS + IDIOM_WORDS + BRAND_WORDS)

NET_WORDS = """
路由器 交换机 带宽 光纤 宽带 流量 丢包 无线 热点 蓝牙 网线 端口 防火墙 内网 外网 代理服务器
加速器 节点 信号强度 断线 重连 登录态 双频 千兆 宽带师傅 测速 网络故障 网络延迟
""".split()

HW_WORDS = """
主板 内存条 固态硬盘 机械硬盘 显卡驱动 电源 散热 风扇 机箱 显示器 分辨率 刷新率 外设
键鼠 摄像头 麦克风 扬声器 读卡器 扩展坞 散热硅脂 拆机 装机 装机单 跑分 降频 老化
""".split()

CAR_WORDS = """
发动机 变速箱 底盘 悬挂 刹车 油门 离合 轮胎 胎压 机油 保养 年检 交强险 违章 扣分 加油
充电桩 续航 里程 电瓶 打不着火 熄火 抖动 异响 刹车片 雨刮 玻璃水 洗车 补漆 定损
""".split()

HOME_WORDS = """
冰箱 洗衣机 空调 热水器 微波炉 电饭锅 油烟机 沙发 床垫 衣柜 鞋柜 窗帘 地漏 水龙头
开关面板 插座 收纳箱 拖把 抹布 除湿 加湿 通风 隔音 采光 甲醛 跳闸 漏水 返潮 打孔
""".split()

COOK_WORDS = """
切丝 切片 焯水 爆香 收汁 勾芡 腌制 翻炒 蒸锅 砂锅 调味 配料 火候 咸淡 出锅 起锅烧油
隔水蒸 小火慢炖 大火收汁 提前解冻 洗净切块 加盐调味
""".split()

FIT_WORDS = """
深蹲 硬拉 卧推 有氧 无氧 拉伸 热身 心率 配速 卡路里 增肌 减脂 体脂率 动作标准 组间休息
核心力量 上肢力量 下肢力量 关节活动 运动损伤 恢复训练
""".split()

GOV_WORDS = """
备案表 审批 盖章 批复 请示 通报 纪要 汇报 督导 考核 预算申请 政策解读 实施细则 试点
落地实施 责任分工 时间节点 工作专班 台账 清单管理 闭环管理
""".split()

PAPER_WORDS = """
摘要 关键词 引言 方法论 实验结果 讨论 参考文献 引用格式 综述 对照组 实验组 显著性
样本量 变量控制 复现性 消融实验 基线模型 评测指标 数据分布 研究假设
""".split()

CHAT_WORDS = """
尽快回复 麻烦看一下 我先看下 稍等我查 已经改好 你确认下 我这边没问题 明天给你
我来安排 按计划推进 有进展同步 先按这个来 我理解一下 稍后同步 需要我做什么 收到
现在处理 辛苦了 麻烦你了 抱歉晚了 我马上到 稍等片刻 我看下再说
是的
""".split()

# 界面里的「栏/框/条」——这类词句子合成经常选错（shurulan 给「输入蓝」），
# 因为「蓝 lan 7677」比「栏 lan 1903」常见，而「输入栏」整个词又没收进词典。
UIT_WORDS = """
输入栏 聊天栏 消息栏 通知栏 搜索栏 地址栏 状态栏 菜单栏 工具栏 任务栏 侧边栏 导航栏
标题栏 评论栏 候选栏 分栏 双栏 单栏 信息栏 操作栏 收藏栏 书签栏 播放栏 进度栏 标签栏
输入框 搜索框 对话框 弹窗 下拉菜单 右键菜单 折叠面板 列表项 侧滑 悬浮窗 气泡提示
输入法 候选框 候选栏 表情栏 快捷栏 侧边栏 工具栏 状态栏
""".split()


DOMAIN_WORDS_2 = (NET_WORDS + HW_WORDS + CAR_WORDS + HOME_WORDS + COOK_WORDS + FIT_WORDS + GOV_WORDS
                  + PAPER_WORDS + CHAT_WORDS + UIT_WORDS + FRAME_WORDS)

PLACE_WORDS = """
北京 上海 天津 重庆 河北 山西 辽宁 吉林 黑龙江 江苏 浙江 安徽 福建 江西 山东 河南 湖北 湖南
广东 海南 四川 贵州 云南 陕西 甘肃 青海 台湾 内蒙古 广西 西藏 宁夏 新疆 香港 澳门
广州 深圳 杭州 南京 苏州 成都 武汉 西安 长沙 郑州 青岛 大连 宁波 厦门 福州 合肥 济南 昆明
石家庄 太原 沈阳 长春 哈尔滨 南昌 南宁 贵阳 兰州 西宁 银川 乌鲁木齐 呼和浩特 拉萨 海口
珠海 佛山 东莞 无锡 常州 温州 绍兴 嘉兴 台州 金华 泉州 烟台 潍坊 徐州 洛阳 唐山 保定
雄安 浦东 中关村 陆家嘴 西湖 鼓楼 天河 朝阳 海淀 通州 顺义 昌平 亦庄 高新 经开 江北
日本 韩国 美国 英国 法国 德国 意大利 西班牙 葡萄牙 荷兰 瑞士 瑞典 挪威 丹麦 芬兰 俄罗斯
加拿大 澳大利亚 新西兰 新加坡 马来西亚 泰国 越南 印度 巴西 阿根廷 墨西哥 埃及 南非 以色列
东京 首尔 伦敦 巴黎 柏林 罗马 阿姆斯特丹 苏黎世 纽约 旧金山 洛杉矶 西雅图 波士顿 芝加哥
多伦多 温哥华 悉尼 墨尔本 奥克兰 迪拜 曼谷 新加坡市
""".split()

SURNAME_WORDS = """
王 李 张 刘 陈 杨 黄 赵 吴 周 徐 孙 马 朱 胡 郭 何 高 林 罗 郑 梁 谢 宋 唐 许 韩 冯 邓
曹 彭 曾 肖 田 董 袁 潘 于 蒋 蔡 余 杜 叶 程 苏 魏 吕 丁 任 沈 姚 卢 姜 崔 钟 谭 陆 汪
范 金 石 廖 贾 夏 韦 付 方 白 邹 孟 熊 秦 邱 江 尹 薛 闫 段 雷 侯 龙 史 陶 黎 贺 顾 毛
郝 龚 邵 万 钱 严 覃 武 戴 莫 孔 向 汤
""".split()

NAME_WORDS = """
建国 建华 志强 志明 志刚 晓明 晓东 晓峰 晓燕 小燕 小明 小刚 小丽 小红 小军 小平 文博
国伟 国强 国华 家豪 家明 家乐 海涛 海峰 海燕 海龙 春梅 春华 桂英 玉兰 秀英 秀兰 秀珍
丽娟 丽华 丽萍 丽娜 丽丽 秀华 秀芳 淑芬 淑华 美满 美玲 玉梅 玉华 玉珍 金凤 金花 凤英
伟华 伟明 伟东 志远 志鹏 志豪 振华 振宇 大伟 大力 立伟 立新 建军 建平 建平 建强 建文
永强 永刚 永平 永华 永胜 永康 永红 永军 红梅 红霞 红旗 红兵 红卫 卫东 卫华 卫平
国庆 国栋 国平 国良 国富 学军 学文 学刚 学良 文军 文华 文明 文杰 文强 文斌 文辉
明辉 明亮 明浩 明远 明哲 天宇 天佑 天翔 天成 星宇 星辰 星宇 宇航 宇轩 宇泽 宇辰
子轩 子墨 子涵 子豪 子睿 子航 子涵 梓涵 梓轩 梓萱 一诺 依诺 可馨 可欣 欣怡 佳怡 梦琪
诗涵 诗琪 雨萱 雨桐 雨欣 雨涵 若曦 若彤 亦菲 思远 思涵 思琪 雅静 雅琪 雅婷 静怡 静雯
志远 浩然 浩宇 浩轩 嘉豪 嘉怡 家怡 博文 博涵 睿泽 瑞泽 天赐 承恩 峻熙 俊熙 明轩 浩轩
""".split()

DOMAIN_WORDS_3 = PLACE_WORDS + SURNAME_WORDS + NAME_WORDS

def load_base_pinyin() -> dict[str, str]:
    """词 → 词典里现成的拼音。多音字让 pypinyin 猜不可靠（微调 → wei diao），
    已经收在词典里的词直接沿用原拼音，只改权重。"""
    out: dict[str, str] = {}
    if not BASE.exists():
        return out
    body = BASE.read_text("utf-8", errors="replace").splitlines()
    try:
        start = body.index("...") + 1
    except ValueError:
        start = 0
    for line in body[start:]:
        parts = line.split(chr(9))
        if len(parts) >= 2 and parts[0].strip() and not parts[0].startswith("#"):
            out.setdefault(parts[0], parts[1])
    return out


def load_base() -> set[str]:
    words: set[str] = set()
    if not BASE.exists():
        return words
    body = BASE.read_text("utf-8", errors="replace").splitlines()
    try:
        start = body.index("...") + 1
    except ValueError:
        start = 0
    for line in body[start:]:
        head = line.split("\t", 1)[0].strip()
        if head and not head.startswith("#"):
            words.add(head)
    return words


def weight_of(word: str) -> int:
    # pinyin_simp 的权重 p50≈207、p90≈1682：我们这个集子里都是「整句级」的说法，
    # 得排在常见单字词之上，否则一整串拼音打下来会被句子合成挤到后面。
    # 实测：3 音节以上时对手基本是 Rime 的句子合成，得压过它才排到第一；
    # 短前缀不会因此被污染——script_translator 只在整串命中时给候选。
    return {2: 9600, 3: 12000, 4: 12000, 5: 11000, 6: 10000}.get(len(word), 9000)



def merge_into_base(rows, base_path=BASE) -> tuple[int, int]:
    """把词集并进 pinyin_simp.dict.yaml（Rime 只编译主词典，副词典靠 preset 拉不起来）。"""
    text = base_path.read_bytes().decode("utf-8")  # read_text 会把 CRLF 悄悄转成 LF
    crlf = "\r\n" in text
    lines = text.split("\r\n") if crlf else text.split("\n")
    # 文件以换行结尾时 split 末尾是个空串；新词要接在它前面，否则会多出空行、丢掉结尾换行。
    trailing = bool(lines) and lines[-1] == ""
    if trailing:
        lines.pop()
    index = {}
    for i, line in enumerate(lines):
        head = line.split("\t", 1)[0]
        if "\t" in line and head and head not in index:
            index[head] = i
    added = replaced = 0
    for word, pinyin, weight in rows:
        if word in index:
            # 词典里已经有的词只「适度」抬权重：抬到 9600 会把这些常用词做成句子合成里的
            # 强节点，把别的句子带歪。已有的拼音也不动（多音字它写得对）。
            parts = lines[index[word]].split("\t")
            try:
                current = int(float(parts[2])) if len(parts) > 2 else 0
            except ValueError:
                current = 0
            target = max(current, min(weight, 3000))
            row = f"{word}\t{parts[1]}\t{target}"
            if lines[index[word]] != row:
                lines[index[word]] = row
                replaced += 1
        else:
            lines.append(f"{word}\t{pinyin}\t{weight}")
            index[word] = len(lines) - 1
            added += 1
    if trailing:
        lines.append("")
    body = ("\r\n" if crlf else "\n").join(lines)
    base_path.write_text(body, "utf-8", newline="")
    return added, replaced


def set_char_weights(weights: dict[str, int], base_path=BASE) -> int:
    """单字直接定权重（merge_into_base 对已有词封顶 3000，单字要排进前两位得单独给）。
    多音字每个读音一行，都改成同一个值。"""
    text = base_path.read_bytes().decode("utf-8")  # read_text 会把 CRLF 悄悄转成 LF
    newline = "\r\n" if "\r\n" in text else "\n"
    lines = text.split(newline)
    changed = 0
    for i, line in enumerate(lines):
        parts = line.split("\t")
        if len(parts) == 3 and parts[0] in weights and parts[2] != str(weights[parts[0]]):
            lines[i] = f"{parts[0]}\t{parts[1]}\t{weights[parts[0]]}"
            changed += 1
    base_path.write_text(newline.join(lines), "utf-8", newline="")
    return changed


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--stats", action="store_true")
    ap.add_argument("--out", default=str(TARGET))
    ap.add_argument("--merge", action="store_true", help="并进 pinyin_simp.dict.yaml")
    args = ap.parse_args()

    try:
        from pypinyin import Style, lazy_pinyin
    except ImportError:
        print("需要 pypinyin：pip install pypinyin", file=sys.stderr)
        return 1

    base = load_base()
    base_pinyin = load_base_pinyin()
    seen: set[str] = set()
    rows: list[tuple[str, str, int]] = []
    # AI 词单独一遍：像「幻觉/蒸馏/微调」这种词典里早就有的，权重只有几百，
    # 打整串时会被句子合成压掉，所以这里连已存在的词也一并改写权重。
    # 名字、地名不能用技术词那档权重（9600~12000）：zhangli 会先出「张丽/张礼」，
    # 把「张力」挤到第四。名字「打全拼能出」就够了，只有用户自己选过一次
    # （combo 学习）才该排第一。地名同理，但它比名字常见，给档高一点。
    PLACE_WORDS_SET = set(PLACE_WORDS)
    NAME_WEIGHT = {2: 240, 3: 420, 4: 600, 5: 800}
    PLACE_WEIGHT = {2: 1500, 3: 2000, 4: 2200, 5: 2400, 6: 2600}

    def weight_named(word: str, table: dict[int, int]) -> int:
        return table.get(len(word), table[max(table)])

    for word in AI_WORDS + DOMAIN_WORDS + DOMAIN_WORDS_2:
        word = word.strip()
        if not word or word in seen:
            continue
        seen.add(word)
        known = PINYIN_FIX.get(word) or base_pinyin.get(word)
        if known:
            rows.append((word, known, weight_of(word)))
            continue
        syllables = [s.lower().replace("ü", "v") for s in lazy_pinyin(word, style=Style.NORMAL, errors="ignore")]
        syllables = [s for s in syllables if s.isalpha()]
        if not syllables:
            continue
        rows.append((word, " ".join(syllables), weight_of(word)))

    # 名字、地名单独一遍：已被原版词典收下的（美国/北京/明亮）不动，只加我们新补的。
    for word in PLACE_WORDS + SURNAME_WORDS + NAME_WORDS:
        word = word.strip()
        if not word or word in seen or len(word) < 2 or word in base:
            continue
        seen.add(word)
        syllables = [x.lower().replace("ü", "v") for x in lazy_pinyin(word, style=Style.NORMAL, errors="ignore")]
        syllables = [x for x in syllables if x.isalpha()]
        if not syllables:
            continue
        table = PLACE_WEIGHT if word in PLACE_WORDS_SET else NAME_WEIGHT
        rows.append((word, PINYIN_FIX.get(word, " ".join(syllables)), weight_named(word, table)))

    for word in WORDS + WORDS2.split() + EXTRA:
        word = word.strip()
        if not word or word in seen or word in base:
            continue
        seen.add(word)
        syllables = [s.lower().replace("ü", "v") for s in lazy_pinyin(word, style=Style.NORMAL, errors="ignore")]
        syllables = [s for s in syllables if s.isalpha()]
        if not syllables or "".join(syllables).isascii() is False:
            continue
        rows.append((word, PINYIN_FIX.get(word, " ".join(syllables)), weight_of(word)))

    rows.sort(key=lambda row: (-len(row[0]), row[0]))
    if args.stats:
        print(f"候选 {len(seen)} 条，实际写入 {len(rows)} 条（跳过已在 pinyin_simp 的）")
        for row in rows[:10]:
            print("  ", row)
        return 0

    header = (
        "# 由 Addons/tools/make_lexicon.py 生成，别手改；改词请改脚本里的词表。\n"
        "---\nname: openime_extra\nversion: \"1\"\nsort: by_weight\n"
        "use_preset_vocabulary: false\n...\n"
    )
    body = "".join(f"{w}\t{p}\t{n}\n" for w, p, n in rows)
    pathlib.Path(args.out).write_text(header + body, encoding="utf-8")
    print(f"写出 {args.out}：{len(rows)} 条")
    if args.merge:
        added, replaced = merge_into_base(rows)
        print(f"并进 pinyin_simp.dict.yaml：新增 {added}、改写 {replaced}")
        print(f"单字权重：改写 {set_char_weights(CHAR_WEIGHT)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
