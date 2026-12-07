
(() => {
  const reduce = matchMedia("(prefers-reduced-motion: reduce)").matches;

  // 入场：每节标题→正文→图，错开出现
  const io = new IntersectionObserver((entries) => {
    for (const e of entries) {
      if (e.isIntersecting) { e.target.classList.add("in"); io.unobserve(e.target); }
    }
  }, { rootMargin: "-8% 0px -12% 0px", threshold: 0.05 });

  for (const el of document.querySelectorAll(".rise, .shutter")) io.observe(el);
  // 首屏的图不等滚动
  requestAnimationFrame(() => document.getElementById("heroShot").classList.add("in"));

  // 分词切片：全部取自词典里的真实词条与真实顺序
  const slice = {
    gonggongjiaotong: ["公共交通", "公共", "公交", "公共汽车"],
    nihao: ["你好", "拟好", "你", "拟", "尼"],
    shi: ["是", "时", "事", "使", "市", "式"],
    women: ["我们", "我没", "我妈", "我吗"],
    jintiantianqibucuo: ["今天天气不错", "今天", "进", "金", "近"],
    caozhangyingfeieryuetian: ["草长莺飞二月天", "草长", "操作", "草"],
    zhangqixue: ["张祈雪", "张琪学", "张琪雪", "张琦"],
    lan: ["蓝", "烂", "栏", "兰", "懒", "岚"],
    nan: ["男", "难", "南", "喃", "楠", "囡"],
    shurulan: ["输入栏", "输入", "书", "输"],
    liaotianlan: ["聊天栏", "聊天", "廖天兰"],
    kafeiji: ["咖啡机", "开机", "咖啡"],
    damoxing: ["大模型", "打模型", "大", "达"],
    api: ["api", "阿婆", "挨批"],
    woshiyishi: ["我试一试", "我是意识", "我是", "我市"],
    woshizhongguoren: ["我市中国人", "我是中国人", "我是", "我市"],
    zhengque: ["正确", "证却", "整缺"],
    zhenque: ["正确", "真确", "珍却"],
    penyou: ["朋友", "盆友", "喷油"],
    wimen: ["我们", "微门"],
    liuyang: ["留言", "留洋", "浏阳"],
    zhangli: ["站立", "张力", "张立", "张丽"],
    chenmo: ["沉默", "沉没", "陈默"]
  };

  const input = document.getElementById("pinyin");
  const answer = document.getElementById("answer");
  const total = document.getElementById("total");
  const bytesEl = document.getElementById("bytes");
  const slider = document.getElementById("mynum");

  function render() {
    const code = input.value.trim().toLowerCase().replace(/[^a-z]/g, "");
    if (!code) { answer.innerHTML = '<span class="meta">输入拼音，这里是候选窗会给出的词。</span>'; return; }
    const words = slice[code];
    if (!words) {
      answer.innerHTML = '<span class="meta">这段拼音不在演示切片里（页面只带了 22 组真实词条）。用下面几个例子试试，或装上之后随便打。</span>';
      return;
    }
    answer.innerHTML = '<span class="meta">候选，按 1–9 选：</span><span class="cand">' +
      words.map((w, i) => `<span><i>${i + 1}</i>${w}</span>`).join("") + "</span>";
  }

  input.addEventListener("input", render);
  for (const btn of document.querySelectorAll(".samples button")) {
    btn.addEventListener("click", () => { input.value = btn.dataset.code; input.focus(); render(); });
  }
  render();

  const base = 212574;
  const perLine = 26.2;
  function paint() {
    const extra = Number(slider.value);
    const rows = base + extra;
    total.textContent = rows.toLocaleString("en-US").replace(/,/g, " ");
    const mb = (rows * perLine) / 1024 / 1024;
    bytesEl.textContent = mb.toFixed(2) + " MB";
  }
  slider.addEventListener("input", paint);
  paint();
})();
