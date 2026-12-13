// Scroll reveals, table-of-contents highlighting, heading anchors and the gallery buttons.
(() => {
  const reveals = document.querySelectorAll(".reveal");
  if ("IntersectionObserver" in window) {
    const io = new IntersectionObserver((entries) => {
      for (const e of entries) {
        if (e.isIntersecting) { e.target.classList.add("in"); io.unobserve(e.target); }
      }
    }, { rootMargin: "0px 0px -8% 0px", threshold: 0.08 });
    // Stagger siblings that come into view together.
    reveals.forEach((el) => {
      const sibs = [...el.parentElement.children].filter((c) => c.classList.contains("reveal"));
      el.style.transitionDelay = `${Math.min(sibs.indexOf(el), 6) * 70}ms`;
      io.observe(el);
    });
  } else {
    reveals.forEach((el) => el.classList.add("in"));
  }

  // Close the mobile menu after picking a link.
  document.querySelectorAll(".globalnav-links a").forEach((a) =>
    a.addEventListener("click", () => { const t = document.getElementById("nav-toggle"); if (t) t.checked = false; }));

  // Heading anchors.
  document.querySelectorAll(".doc-body h2[id], .doc-body h3[id]").forEach((h) => {
    const a = document.createElement("a");
    a.className = "anchor"; a.href = `#${h.id}`; a.textContent = "#"; a.setAttribute("aria-label", "Link to this section");
    h.appendChild(a);
  });

  // Highlight the section being read in the sidebar.
  const links = [...document.querySelectorAll(".doc-toc a")];
  if (links.length) {
    const byId = new Map(links.map((a) => [decodeURIComponent(a.hash.slice(1)), a]));
    const heads = [...document.querySelectorAll(".doc-body h2[id], .doc-body h3[id]")].filter((h) => byId.has(h.id));
    let ticking = false;
    const update = () => {
      ticking = false;
      let cur = heads[0];
      for (const h of heads) { if (h.getBoundingClientRect().top < 120) cur = h; else break; }
      links.forEach((a) => a.classList.remove("active"));
      const a = cur && byId.get(cur.id);
      if (a) {
        a.classList.add("active");
        const toc = document.querySelector(".doc-toc");
        if (toc && toc.scrollHeight > toc.clientHeight) {
          const r = a.getBoundingClientRect(), tr = toc.getBoundingClientRect();
          if (r.top < tr.top || r.bottom > tr.bottom) toc.scrollTop += r.top - tr.top - tr.height / 2;
        }
      }
    };
    addEventListener("scroll", () => { if (!ticking) { ticking = true; requestAnimationFrame(update); } }, { passive: true });
    update();
    // On small screens the contents start collapsed.
    if (matchMedia("(max-width: 860px)").matches) document.querySelector(".doc-toc details")?.removeAttribute("open");
  }

  // Gallery arrows.
  const gallery = document.querySelector(".gallery");
  document.querySelectorAll(".gallery-btn").forEach((b) =>
    b.addEventListener("click", () => {
      const fig = gallery.querySelector("figure");
      gallery.scrollBy({ left: Number(b.dataset.dir) * (fig.offsetWidth + 24), behavior: "smooth" });
    }));
})();
