# SpriteExt 游戏侧翻转与旧参考差异

用户已明确选择保留游戏侧 `SpriteExt.flippedX/flippedY` 翻转。旧 Creator 仅保存这些字段，未把翻转应用到画面。
以下用例按语义差异单列；其余用例继续严格对拍，不宣称全库零差异。
原始 RGBA 差异不修改，这份清单不表示这些预制内的全部差异都由翻转造成。
“层级激活”来自旧快照，仅用于报告，不等同于节点最终像素可见，也不用于控制候选渲染。

参考集：`M:/png`，共 2655 个用例。本清单含 14 个预制、17 个 SpriteExt 组件；其余 2641 个用例独立统计。

生成依据：`python tests/gpu_engine_baseline.py --audit-only --output-root <新的结果目录>` 输出的 `semantic-differences.json`。

| 预制 | 组件索引 | 节点路径 | 翻转 | 组件启用 | 旧参考中层级激活 |
| --- | ---: | --- | --- | --- | --- |
| `Baizhan/PanelBZSkillDistribute` | 185 | `PanelBZSkillDistribute/AniAll/WidgetAniLeft/WidgetAnchorDistribute/WidgetTitle/ImgBg` | X | 是 | 否 |
| `Chat/VoiceChat/WidgetVoiceChatContent` | 690 | `WidgetVoiceChatContent/AniAll/WidgetAniLeft/WidgetAniLeft/WidgetAnchorLeft/LayoutBtnVoiceChatRoom/TogListeningRoom/ImgMicState` | X | 是 | 否 |
| `Chat/VoiceChat/WidgetVoiceChatContent` | 711 | `WidgetVoiceChatContent/AniAll/WidgetAniLeft/WidgetAniLeft/WidgetAnchorLeft/LayoutBtnVoiceChatRoom/TogListeningRoom2/ImgMicState1` | X | 是 | 否 |
| `Collection/NewRoad/PanelRoadCollection` | 1994 | `PanelRoadCollection/AniAll/WidgetAniMiddle/WidgetAniLeft/WidgetAnchorLeft/LayoutCollectionLeftCategory/TogDay/ImgRedPoint` | Y | 是 | 否 |
| `Collection/NewRoad/PanelRoadCollection` | 2088 | `PanelRoadCollection/AniAll/WidgetAniMiddle/WidgetAniLeft/WidgetAnchorLeft/LayoutCollectionLeftCategory/TogSecretArea/ImgRedPoint` | Y | 是 | 否 |
| `Collection/NewRoad/PanelRoadCollection` | 2301 | `PanelRoadCollection/AniAll/WidgetAniMiddle/WidgetAniLeft/WidgetAnchorLeft/LayoutCollectionLeftCategory/TogRest/ImgRedPoint` | Y | 是 | 否 |
| `Collection/NewRoad/WidgetSeasonLevelTitle` | 44 | `WidgetSeasonLevelTitle/ImgRedPoint` | Y | 是 | 否 |
| `Gift/PanelWithdrawMoneyPop` | 321 | `PanelWithdrawMoneyPop/AniAll/WidgetAniMiddle/WidgetAnchorMiddle/WidgetInput/WidgetNumofGold/WidgetNumofGoldTotal/BtnMin/ImgBtnBg_Min` | X | 是 | 是 |
| `Loading/PanelLoading` | 5 | `PanelLoading/WidgetBg/ImgBg001` | X | 是 | 是 |
| `Loading/PanelLoadingTop` | 4 | `PanelLoadingTop/$bg_ImgBlackBg` | X | 是 | 是 |
| `MainCity/ProgressBar/SkillProgress_MingJiao` | 8 | `SkillProgress_MingJiao/ImgSkillProgress1` | X | 是 | 是 |
| `PvP/PVPCAMP/CampConductor/WidgeManageCampFactionCell` | 51 | `WidgeManageCampFactionCell/WidgeCampFactionCell` | X | 是 | 是 |
| `RichMan/PanelRichmanSettlement` | 326 | `PanelRichmanSettlement/AniAll/WidgetAniMiddle/WidgetAnchorMiddel/WidgetPlayerInfo/LayoutPlayerItems/WidgetPlayerItem1/ImgMoneyBg` | X | 是 | 否 |
| `Shopping/BuildDyeing/PanelCoinShopBuildDyeing` | 50 | `PanelCoinShopBuildDyeing/AniAll/WidgetAniRightRightTop/WidgetAnchorRightTop/LayoutRightTop/LayoutCurrency/BtnImport/ImgImport` | X | 是 | 是 |
| `Shopping/BuildDyeing/PanelOutfitDyeing` | 39 | `PanelOutfitDyeing/AniAll/WidgetAniRightRightTop/WidgetAnchorRightTop/LayoutRightTop/LayoutCurrency/BtnImport/ImgImport` | X | 是 | 是 |
| `Shopping/BuildDyeing/WidgetOutfitColorAdjust` | 72 | `WidgetOutfitColorAdjust/TogOpen/WidgetSelected/WidgetColorList/LayoutContent/LayoutColor/BtnCopy/ImgImport` | X | 是 | 是 |
| `Task/WidgetSwordMemoriesVersionBtn` | 57 | `WidgetSwordMemoriesVersionBtn/WidgetReward/BtnReward/WidgetComingSoon/ImgBubble` | Y | 是 | 否 |
