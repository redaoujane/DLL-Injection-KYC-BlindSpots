import os
import sys
import time
import json
import subprocess
import tkinter as tk
from tkinter import filedialog, messagebox, ttk, scrolledtext
import psutil
from PIL import Image, ImageTk, ImageEnhance, ImageFilter, ImageOps

try:
    import cv2
except ImportError:
    cv2 = None

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
CONFIG_PATH = os.path.join(BASE_DIR, "gui_config.json")
INJECTOR_PATH = os.path.join(BASE_DIR, "Injector.exe")
DLL_PATH = os.path.join(BASE_DIR, "HookCamera.dll")
INI_PATH = os.path.join(BASE_DIR, "camera.ini")
LOG_PATH = os.path.join(BASE_DIR, "HookCamera.log")

FRAME_W = 1280
FRAME_H = 720

DEFAULT_BROWSERS = {
    "Google Chrome (Standard)": r"C:\Program Files\Google\Chrome\Application\chrome.exe",
    "Microsoft Edge": r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
    "Ungoogled Chromium (Your Custom)": r"C:\Users\dmn1\Documents\chrome camera\ungoogled-chromium-portable.exe"
}

BG_MAIN = "#121212"
BG_PANEL = "#1e1e1e"
FG_TEXT = "#ffffff"
ACCENT_RED = "#e53935"


class ScrollableFrame(ttk.Frame):
    def __init__(self, container, *args, **kwargs):
        super().__init__(container, *args, **kwargs)
        canvas = tk.Canvas(self, bg=BG_PANEL, highlightthickness=0)
        scrollbar = ttk.Scrollbar(self, orient="vertical", command=canvas.yview)
        self.scrollable_frame = tk.Frame(canvas, bg=BG_PANEL)

        self.scrollable_frame.bind(
            "<Configure>",
            lambda e: canvas.configure(scrollregion=canvas.bbox("all"))
        )
        canvas.create_window((0, 0), window=self.scrollable_frame, anchor="nw")
        canvas.configure(yscrollcommand=scrollbar.set)

        canvas.bind("<MouseWheel>", lambda e: canvas.yview_scroll(int(-1*(e.delta/120)), "units"))
        self.scrollable_frame.bind("<MouseWheel>", lambda e: canvas.yview_scroll(int(-1*(e.delta/120)), "units"))

        canvas.pack(side="left", fill="both", expand=True)
        scrollbar.pack(side="right", fill="y")


class CameraReplacerApp:
    def __init__(self, root):
        self.root = root
        self.root.title("Live Camera Studio")
        self.root.geometry("550x850")
        self.root.minsize(500, 600)
        self.root.configure(bg=BG_MAIN)

        self.browser_path = ""
        self.base_img = None
        self.overlay_img = None
        self.processed_overlay = None
        self.tk_img = None

        self.drag_start_x = 0
        self.drag_start_y = 0
        self.target_layer = tk.StringVar(value="overlay")

        self.base_offset_x, self.base_offset_y = 0, 0
        self.overlay_offset_x, self.overlay_offset_y = 0, 0

        self.is_replaced = True
        self.frame_counter = 0
        self.current_frame_path = ""

        self.render_timer = None
        self.is_dragging = False

        self.video_cap = None
        self.video_playing = False
        self.video_fps = 30
        self.video_loop_id = None

        self.load_config()
        self.setup_styles()
        self.setup_ui()

        try:
            self.root.after(500, self.auto_start)
        except tk.TclError:
            pass

    def load_config(self):
        if os.path.exists(CONFIG_PATH):
            try:
                with open(CONFIG_PATH, "r", encoding="utf-8") as f:
                    cfg = json.load(f)
                    self.browser_path = cfg.get("browser_path", "")
            except Exception:
                pass
        if not self.browser_path or not os.path.exists(self.browser_path):
            self.browser_path = DEFAULT_BROWSERS["Ungoogled Chromium (Your Custom)"]
            if not os.path.exists(self.browser_path):
                self.prompt_browser_path()

    def save_config(self):
        try:
            with open(CONFIG_PATH, "w", encoding="utf-8") as f:
                json.dump({"browser_path": self.browser_path}, f)
        except Exception:
            pass

    def prompt_browser_path(self):
        messagebox.showinfo("Setup", "Please select the browser executable file.")
        path = filedialog.askopenfilename(title="Select Browser Executable", filetypes=[("Executable", "*.exe")])
        if path:
            self.browser_path = path
            self.save_config()
        else:
            try:
                self.root.destroy()
            except Exception:
                pass

    def setup_styles(self):
        style = ttk.Style()
        style.theme_use("clam")
        style.configure("Red.TButton", font=("Segoe UI", 9, "bold"), background=ACCENT_RED, foreground="white", borderwidth=0, padding=6)
        style.map("Red.TButton", background=[("active", "#ff5252")])
        style.configure("Dark.TButton", font=("Segoe UI", 9), background="#333333", foreground="white", borderwidth=0, padding=5)
        style.map("Dark.TButton", background=[("active", "#444444")])
        style.configure("TRadiobutton", background=BG_PANEL, foreground=FG_TEXT, font=("Segoe UI", 9))
        style.map("TRadiobutton", background=[("active", BG_PANEL)])

    def setup_ui(self):
        top_bar = tk.Frame(self.root, bg=BG_MAIN, pady=5, padx=5)
        top_bar.pack(fill="x")

        tk.Label(top_bar, text="Browser:", bg=BG_MAIN, fg=FG_TEXT, font=("Segoe UI", 9)).pack(side="left", padx=2)
        self.browser_combo = ttk.Combobox(top_bar, values=list(DEFAULT_BROWSERS.keys()), width=14, state="readonly")
        self.browser_combo.pack(side="left", padx=2)
        self.browser_combo.set("Ungoogled Chromium (Your Custom)")
        self.browser_combo.bind("<<ComboboxSelected>>", self.on_browser_select)

        ttk.Button(top_bar, text="⏸️ Real Cam", style="Dark.TButton", command=self.toggle_camera).pack(side="left", padx=2)
        ttk.Button(top_bar, text="🚀 Launch", style="Red.TButton", command=self.restart_all).pack(side="left", padx=2)
        ttk.Button(top_bar, text="📄 Logs", style="Dark.TButton", command=self.show_logs_window).pack(side="right", padx=2)

        self.status_lbl = tk.Label(self.root, text="Status: Replacement Active", bg=BG_MAIN, fg="#4caf50", font=("Segoe UI", 9, "bold"))
        self.status_lbl.pack(fill="x", padx=10, pady=(0, 5))

        self.main_scroll = ScrollableFrame(self.root)
        self.main_scroll.pack(fill="both", expand=True)
        container = self.main_scroll.scrollable_frame

        tk.Label(container, text="Camera Preview", bg=BG_PANEL, fg=FG_TEXT, font=("Segoe UI", 11, "bold")).pack(anchor="w", pady=(10, 5), padx=10)
        
        self.canvas = tk.Canvas(container, width=400, height=225, bg="black", highlightthickness=1, highlightbackground="#333")
        self.canvas.pack(pady=5, padx=10, fill="x")
        self.canvas.bind("<ButtonPress-1>", self.on_canvas_press)
        self.canvas.bind("<B1-Motion>", self.on_canvas_drag)
        self.canvas.bind("<ButtonRelease-1>", self.on_canvas_release)
        self.canvas.bind("<MouseWheel>", self.on_mousewheel)

        btn_frame = tk.Frame(container, bg=BG_PANEL)
        btn_frame.pack(fill="x", pady=10, padx=10)
        ttk.Button(btn_frame, text="🖼️ Background", style="Dark.TButton", command=self.load_base_image).pack(side="left", expand=True, fill="x", padx=(0, 5))
        ttk.Button(btn_frame, text="✨ Overlay", style="Dark.TButton", command=self.load_overlay_image).pack(side="left", expand=True, fill="x", padx=5)
        ttk.Button(btn_frame, text="🎥 Video", style="Red.TButton", command=self.load_video).pack(side="left", expand=True, fill="x", padx=(5, 0))

        tk.Label(container, text="Video Controls", bg=BG_PANEL, fg=ACCENT_RED, font=("Segoe UI", 10, "bold")).pack(anchor="w", pady=(10, 0), padx=10)
        
        self.video_zoom_slider = tk.Scale(container, label="Video Zoom (All)", from_=0.1, to=3.0, resolution=0.01,
                                          orient="horizontal", bg=BG_PANEL, fg=FG_TEXT, highlightbackground=BG_PANEL,
                                          troughcolor="#333", command=self.on_video_zoom)
        self.video_zoom_slider.set(1.0)
        self.video_zoom_slider.pack(fill="x", padx=10, pady=(0, 5))
        self.video_zoom_slider.bind("<MouseWheel>", self.on_mousewheel)

        self.ov_width_slider = tk.Scale(container, label="Width (العرض)", from_=0.1, to=3.0, resolution=0.01,
                                        orient="horizontal", bg=BG_PANEL, fg=FG_TEXT, highlightbackground=BG_PANEL,
                                        troughcolor="#333", command=lambda e: self.schedule_render(True))
        self.ov_width_slider.set(1.0)
        self.ov_width_slider.pack(fill="x", padx=10, pady=2)
        self.ov_width_slider.bind("<MouseWheel>", self.on_mousewheel)

        self.ov_height_slider = tk.Scale(container, label="Height (الطول)", from_=0.1, to=3.0, resolution=0.01,
                                         orient="horizontal", bg=BG_PANEL, fg=FG_TEXT, highlightbackground=BG_PANEL,
                                         troughcolor="#333", command=lambda e: self.schedule_render(True))
        self.ov_height_slider.set(1.0)
        self.ov_height_slider.pack(fill="x", padx=10, pady=2)
        self.ov_height_slider.bind("<MouseWheel>", self.on_mousewheel)

        tk.Frame(container, height=1, bg="#333").pack(fill="x", pady=10, padx=10)
        
        drag_frame = tk.Frame(container, bg=BG_PANEL)
        drag_frame.pack(fill="x", padx=10)
        tk.Label(drag_frame, text="Active Layer:", bg=BG_PANEL, fg="#aaaaaa", font=("Segoe UI", 9)).pack(side="left")
        ttk.Radiobutton(drag_frame, text="Background", variable=self.target_layer, value="base").pack(side="left", padx=5)
        ttk.Radiobutton(drag_frame, text="Overlay/Video", variable=self.target_layer, value="overlay").pack(side="left", padx=5)

        self.base_scale_slider = tk.Scale(container, label="Bg Scale", from_=0.1, to=3.0, resolution=0.05,
                                          orient="horizontal", bg=BG_PANEL, fg=FG_TEXT, highlightbackground=BG_PANEL,
                                          troughcolor="#333", command=lambda e: self.schedule_render(True))
        self.base_scale_slider.set(1.0)
        self.base_scale_slider.pack(fill="x", padx=10, pady=5)
        self.base_scale_slider.bind("<MouseWheel>", self.on_mousewheel)

        tk.Frame(container, height=1, bg="#333").pack(fill="x", pady=10, padx=10)
        tk.Label(container, text="Quick Adjust", bg=BG_PANEL, fg=FG_TEXT, font=("Segoe UI", 11, "bold")).pack(anchor="w", pady=(0, 5), padx=10)

        def create_slider(parent, label, from_, to, default, color="#333"):
            frame = tk.Frame(parent, bg=BG_PANEL)
            frame.pack(fill="x", pady=2, padx=10)
            tk.Label(frame, text=label, bg=BG_PANEL, fg="#aaaaaa", font=("Segoe UI", 9)).pack(anchor="w")
            slider = tk.Scale(frame, from_=from_, to=to, resolution=0.01, orient="horizontal", bg=BG_PANEL,
                              fg=FG_TEXT, highlightbackground=BG_PANEL, troughcolor=color, showvalue=1, bd=0,
                              sliderlength=15, command=lambda e: self.schedule_render(True))
            slider.set(default)
            slider.pack(fill="x")
            slider.bind("<MouseWheel>", self.on_mousewheel) 
            return slider

        self.f_r = create_slider(container, "Red", 0.0, 2.0, 1.0, "#4a1a1a")
        self.f_g = create_slider(container, "Green", 0.0, 2.0, 1.0, "#1a4a1a")
        self.f_b = create_slider(container, "Blue", 0.0, 2.0, 1.0, "#1a1a4a")
        
        self.f_contrast = create_slider(container, "Contrast", 0.0, 3.0, 1.0)
        self.f_brightness = create_slider(container, "Brightness", 0.0, 3.0, 1.0)
        self.f_saturation = create_slider(container, "Saturation", 0.0, 3.0, 1.0)
        self.f_gamma = create_slider(container, "Gamma", 0.1, 3.0, 1.0)
        
        self.f_sharpness = create_slider(container, "Sharpen", 0.0, 5.0, 1.0)
        self.f_blur = create_slider(container, "Blur", 0.0, 10.0, 0.0)

        ttk.Button(container, text="↺ Reset All Filters", style="Red.TButton", command=self.reset_filters).pack(fill="x", pady=20, padx=10)

    def on_video_zoom(self, val):
        self.ov_width_slider.set(val)
        self.ov_height_slider.set(val)
        self.schedule_render(True)

    def on_mousewheel(self, event):
        step = 0.05 if event.delta > 0 else -0.05
        widget = event.widget
        if isinstance(widget, tk.Scale):
            val = widget.get()
            val = max(widget.cget("from"), min(widget.cget("to"), val + step))
            widget.set(val)
            if widget == self.video_zoom_slider:
                self.on_video_zoom(val)
            else:
                self.schedule_render(True)
            return "break"
        elif widget == self.canvas:
            if self.target_layer.get() == "base":
                val = self.base_scale_slider.get()
                val = max(0.1, min(3.0, val + step))
                self.base_scale_slider.set(val)
                self.schedule_render(True)
            else:
                val = self.video_zoom_slider.get()
                val = max(0.1, min(3.0, val + step))
                self.video_zoom_slider.set(val)
                self.on_video_zoom(val)
            return "break"

    def pause_video(self):
        self.video_playing = False
        if self.video_loop_id:
            try:
                self.root.after_cancel(self.video_loop_id)
            except Exception:
                pass
            self.video_loop_id = None

    def stop_video(self):
        self.pause_video()
        if self.video_cap:
            try:
                self.video_cap.release()
            except Exception:
                pass
            self.video_cap = None

    def load_video(self):
        if cv2 is None:
            messagebox.showerror("Missing Library", "Please install OpenCV first:\npip install opencv-python")
            return

        filepath = filedialog.askopenfilename(title="Select Video", filetypes=[("Video Files", "*.mp4;*.avi;*.mkv;*.mov")])
        if not filepath:
            return

        self.stop_video()
        self.video_cap = cv2.VideoCapture(filepath)
        if not self.video_cap.isOpened():
            messagebox.showerror("Error", "Could not open video file.")
            return

        fps = self.video_cap.get(cv2.CAP_PROP_FPS)
        self.video_fps = fps if fps > 0 else 30

        self.is_replaced = True
        self.target_layer.set("overlay")
        self.video_zoom_slider.set(1.0)
        self.ov_width_slider.set(1.0)
        self.ov_height_slider.set(1.0)

        self.video_playing = True
        self.play_video()

    def play_video(self):
        if not self.video_playing or not self.video_cap:
            return

        ret, frame = self.video_cap.read()
        if not ret:
            self.video_cap.set(cv2.CAP_PROP_POS_FRAMES, 0)
            ret, frame = self.video_cap.read()
            if not ret:
                self.stop_video()
                return

        target_w = int(frame.shape[1] * self.ov_width_slider.get())
        target_h = int(frame.shape[0] * self.ov_height_slider.get())

        if target_w > 0 and target_h > 0 and (target_w != frame.shape[1] or target_h != frame.shape[0]):
            frame = cv2.resize(frame, (target_w, target_h), interpolation=cv2.INTER_LINEAR)

        frame_rgb = cv2.cvtColor(frame, cv2.COLOR_BGR2RGB)
        self.overlay_img = Image.fromarray(frame_rgb)

        self.apply_filters_and_render(save_to_disk=True)

        delay_ms = int(1000 / min(self.video_fps, 30))
        self.video_loop_id = self.root.after(delay_ms, self.play_video)

    def schedule_render(self, from_slider=False):
        if self.video_playing:
            return

        if self.render_timer:
            try:
                self.root.after_cancel(self.render_timer)
            except Exception:
                pass

        if self.is_dragging:
            self.render_frame(save_to_disk=False)
        else:
            self.render_timer = self.root.after(80, lambda: self.apply_filters_and_render(True))

    def reset_filters(self):
        self.f_brightness.set(1.0)
        self.f_contrast.set(1.0)
        self.f_saturation.set(1.0)
        self.f_sharpness.set(1.0)
        self.f_blur.set(0.0)
        self.f_r.set(1.0)
        self.f_g.set(1.0)
        self.f_b.set(1.0)
        self.f_gamma.set(1.0)
        self.apply_filters_and_render(True)

    def apply_filters_and_render(self, save_to_disk=True):
        if not self.overlay_img and not self.base_img:
            return

        if self.overlay_img:
            no_filters = (
                self.f_r.get() == 1.0 and self.f_g.get() == 1.0 and self.f_b.get() == 1.0 and
                self.f_brightness.get() == 1.0 and self.f_contrast.get() == 1.0 and
                self.f_saturation.get() == 1.0 and self.f_blur.get() == 0.0 and
                self.f_sharpness.get() == 1.0 and self.f_gamma.get() == 1.0
            )

            if no_filters:
                self.processed_overlay = self.overlay_img
            else:
                img = self.overlay_img.copy()
                if self.f_r.get() != 1.0 or self.f_g.get() != 1.0 or self.f_b.get() != 1.0:
                    r, g, b = img.split()
                    r = r.point(lambda i: min(255, int(i * self.f_r.get())))
                    g = g.point(lambda i: min(255, int(i * self.f_g.get())))
                    b = b.point(lambda i: min(255, int(i * self.f_b.get())))
                    img = Image.merge('RGB', (r, g, b))

                img = ImageEnhance.Brightness(img).enhance(self.f_brightness.get())
                img = ImageEnhance.Contrast(img).enhance(self.f_contrast.get())
                img = ImageEnhance.Color(img).enhance(self.f_saturation.get())
                if self.f_blur.get() > 0:
                    img = img.filter(ImageFilter.GaussianBlur(radius=self.f_blur.get()))
                if self.f_sharpness.get() != 1.0:
                    img = ImageEnhance.Sharpness(img).enhance(self.f_sharpness.get())
                if self.f_gamma.get() != 1.0:
                    gamma_lut = [min(255, int(((i / 255.0) ** (1.0 / self.f_gamma.get())) * 255)) for i in range(256)]
                    img = img.point(gamma_lut * 3)
                self.processed_overlay = img

        self.render_frame(save_to_disk=save_to_disk)

    def load_base_image(self):
        self.stop_video()
        filepath = filedialog.askopenfilename(title="Select Background", filetypes=[("Images", "*.png;*.jpg;*.jpeg;*.bmp")])
        if not filepath:
            return
        self.base_img = Image.open(filepath).convert("RGB")
        self.base_offset_x, self.base_offset_y = 0, 0
        self.base_scale_slider.set(1.0)
        self.is_replaced = True
        self.apply_filters_and_render(True)

    def load_overlay_image(self):
        self.stop_video()
        filepath = filedialog.askopenfilename(title="Select Overlay", filetypes=[("Images", "*.png;*.jpg;*.jpeg;*.bmp")])
        if not filepath:
            return
        img = Image.open(filepath)
        self.overlay_img = img.convert("RGBA") if img.mode == "RGBA" else img.convert("RGB")
        self.overlay_offset_x, self.overlay_offset_y = 0, 0
        self.is_replaced = True
        self.video_zoom_slider.set(1.0)
        self.ov_width_slider.set(1.0)
        self.ov_height_slider.set(1.0)
        self.target_layer.set("overlay")
        self.apply_filters_and_render(True)

    def on_canvas_press(self, event):
        self.is_dragging = True
        self.drag_start_x = event.x
        self.drag_start_y = event.y

    def on_canvas_drag(self, event):
        if not self.base_img and not self.overlay_img:
            return
        dx = int((event.x - self.drag_start_x) * 3.2)
        dy = int((event.y - self.drag_start_y) * 3.2)
        if self.target_layer.get() == "base" and self.base_img:
            self.base_offset_x += dx
            self.base_offset_y += dy
        elif self.target_layer.get() == "overlay" and self.overlay_img:
            self.overlay_offset_x += dx
            self.overlay_offset_y += dy
        self.drag_start_x = event.x
        self.drag_start_y = event.y
        self.schedule_render()

    def on_canvas_release(self, event):
        self.is_dragging = False
        if not self.video_playing:
            self.apply_filters_and_render(True)

    def render_frame(self, save_to_disk=True):
        canvas_full = Image.new("RGB", (FRAME_W, FRAME_H), (0, 0, 0))

        if self.base_img:
            new_w = int(self.base_img.width * self.base_scale_slider.get())
            new_h = int(self.base_img.height * self.base_scale_slider.get())
            if new_w > 0 and new_h > 0:
                resized_base = self.base_img.resize((new_w, new_h), Image.Resampling.BICUBIC)
                canvas_full.paste(resized_base, ((FRAME_W - new_w) // 2 + self.base_offset_x,
                                                 (FRAME_H - new_h) // 2 + self.base_offset_y))

        overlay_to_draw = self.processed_overlay if self.processed_overlay else self.overlay_img
        if overlay_to_draw:
            if self.video_playing:
                new_w = overlay_to_draw.width
                new_h = overlay_to_draw.height
                resized_overlay = overlay_to_draw
            else:
                new_w = int(overlay_to_draw.width * self.ov_width_slider.get())
                new_h = int(overlay_to_draw.height * self.ov_height_slider.get())
                if new_w <= 0 or new_h <= 0:
                    new_w, new_h = 1, 1
                resized_overlay = overlay_to_draw.resize((new_w, new_h), Image.Resampling.BICUBIC)

            if new_w > 0 and new_h > 0:
                paste_x = (FRAME_W - new_w) // 2 + self.overlay_offset_x
                paste_y = (FRAME_H - new_h) // 2 + self.overlay_offset_y
                if resized_overlay.mode == 'RGBA':
                    canvas_full.paste(resized_overlay, (paste_x, paste_y), resized_overlay)
                else:
                    canvas_full.paste(resized_overlay, (paste_x, paste_y))

        canvas_full = ImageOps.mirror(canvas_full)

        if save_to_disk:
            self.frame_counter += 1
            new_filename = f"live_frame_{self.frame_counter % 2}.bmp"
            self.current_frame_path = os.path.join(BASE_DIR, new_filename)

            try:
                canvas_full.save(self.current_frame_path, "BMP")
                # نكتبو ديما المسار (حتى فـ وضعية REAL) باش الـ DLL ما يضيعش الحالة
                self.write_ini(self.current_frame_path, enabled=1 if self.is_replaced else 0)
            except Exception as e:
                print(f"Error saving frame: {e}")

        preview = canvas_full.resize((400, 225), Image.Resampling.BILINEAR)
        self.tk_img = ImageTk.PhotoImage(preview)
        self.canvas.delete("all")
        self.canvas.create_image(200, 112, anchor="center", image=self.tk_img)

    def toggle_camera(self):
        self.is_replaced = not self.is_replaced
        
        if self.is_replaced:
            self.status_lbl.config(text="Status: Replacement Active", fg="#4caf50")
            
         
            if self.overlay_img or self.base_img:
                self.apply_filters_and_render(True)
            elif self.current_frame_path:
              
                self.write_ini(self.current_frame_path, enabled=1)
            
     
            if self.video_cap and not self.video_playing:
                self.video_playing = True
                self.play_video()
        else:
            self.status_lbl.config(text="Status: Showing Real Camera", fg="#ff9800")
    
            self.pause_video()
     
            if self.current_frame_path:
                self.write_ini(self.current_frame_path, enabled=0)

    def write_ini(self, img_path, enabled=1):
  
        if not img_path:
            img_path = self.current_frame_path
        if not img_path:
            return False
        
        ini_content = f"""[calibration]
enabled={enabled}
replace_enabled={enabled}
offset_x=0
offset_y=0
scale=1.00
replace_image={img_path}
"""
    
        for attempt in range(10):
            try:
                with open(INI_PATH, "w", encoding="ascii", errors="ignore") as f:
                    f.write(ini_content)
                    f.flush()
           
                try:
                    os.utime(INI_PATH, None)
                except Exception:
                    pass
                return True
            except PermissionError:
              
                if attempt < 9:
                    time.sleep(0.02)
            except Exception as e:
                print(f"Error writing INI: {e}")
                return False
        print("Failed to write INI after 10 attempts")
        return False

    def show_logs_window(self):
        log_win = tk.Toplevel(self.root)
        log_win.title("Live Logs")
        log_win.geometry("500x400")
        log_win.configure(bg=BG_MAIN)

        log_box = scrolledtext.ScrolledText(log_win, bg="#000000", fg="#00ff00", font=("Consolas", 9))
        log_box.pack(fill="both", expand=True, padx=10, pady=10)
        log_box.config(state="disabled")

        def update_logs():
            if os.path.exists(LOG_PATH):
                try:
                    with open(LOG_PATH, "r", encoding="utf-8", errors="ignore") as f:
                        lines = f.readlines()[-50:]
                        log_box.config(state="normal")
                        log_box.delete(1.0, tk.END)
                        log_box.insert(tk.END, "".join(lines))
                        log_box.see(tk.END)
                        log_box.config(state="disabled")
                except Exception:
                    pass
            if log_win.winfo_exists():
                log_win.after(1000, update_logs)
        update_logs()

    def on_browser_select(self, event):
        selected = self.browser_combo.get()
        if selected in DEFAULT_BROWSERS:
            self.browser_path = DEFAULT_BROWSERS[selected]
            self.save_config()

    def get_browser_pid(self):
        target_exe = os.path.basename(self.browser_path).lower()
        for proc in psutil.process_iter(['pid', 'name', 'cmdline']):
            try:
                if proc.info['name'] and proc.info['name'].lower() == target_exe and proc.info['cmdline']:
                    cmdline = ' '.join(proc.info['cmdline'])
                    if "camtest_multi" in cmdline and '--type=' not in cmdline:
                        return proc.info['pid']
            except Exception:
                pass
        return None

    def auto_start(self):
        self.restart_all()

    def restart_all(self):
        if not os.path.exists(self.browser_path):
            return
        self.status_lbl.config(text="Status: Closing old browsers...", fg="#ff9800")
        self.root.update()

        target_exe = os.path.basename(self.browser_path).lower()
        for proc in psutil.process_iter(['pid', 'name', 'cmdline']):
            try:
                if proc.info['name'] and proc.info['name'].lower() == target_exe and proc.info['cmdline']:
                    cmdline = ' '.join(proc.info['cmdline'])
                    if "camtest_multi" in cmdline:
                        proc.kill()
            except Exception:
                pass
        time.sleep(2)

        browser_dir = os.path.dirname(self.browser_path)
        args = [
            "--no-sandbox",
            "--disable-features=RendererCodeIntegrity",
            "--disable-background-timer-throttling",
            "--disable-backgrounding-occluded-windows",
            "--disable-renderer-backgrounding",
            "--enable-features=RunVideoCaptureServiceInBrowserProcess",
            "--disable-web-security",
            "--disable-site-isolation-trials",
            "--ignore-certificate-errors",
            f"--user-data-dir={os.environ['TEMP']}\\camtest_multi",
        ]

        try:
            subprocess.Popen([self.browser_path] + args, cwd=browser_dir)
        except Exception:
            return

        self.status_lbl.config(text="Status: Waiting for PID...", fg="#ff9800")
        self.root.update()

        pid = None
        for _ in range(15):
            pid = self.get_browser_pid()
            if pid:
                break
            time.sleep(1)

        if pid:
            self.status_lbl.config(text=f"Status: Injecting (PID {pid})...", fg="#ff9800")
            self.root.update()
            try:
                subprocess.run([INJECTOR_PATH, str(pid), DLL_PATH], creationflags=subprocess.CREATE_NO_WINDOW)
                self.status_lbl.config(text="Status: Injected & Ready", fg="#4caf50")
            except Exception:
                self.status_lbl.config(text="Status: Injection Failed", fg=ACCENT_RED)


if __name__ == "__main__":
    root = tk.Tk()
    app = CameraReplacerApp(root)
    root.mainloop()