use tauri::{Manager, PhysicalPosition, PhysicalSize};

fn available_inner(work: PhysicalSize<u32>, frame: PhysicalSize<u32>) -> PhysicalSize<u32> {
    PhysicalSize::new(
        work.width.saturating_sub(frame.width + 24).max(1),
        work.height.saturating_sub(frame.height + 24).max(1),
    )
}

fn fit_to_work_area(window: &tauri::WebviewWindow) -> tauri::Result<()> {
    let Some(monitor) = window.current_monitor()?.or(window.primary_monitor()?) else {
        return Ok(());
    };
    let work = monitor.work_area();
    let inner = window.inner_size()?;
    let outer = window.outer_size()?;
    let frame = PhysicalSize::new(
        outer.width.saturating_sub(inner.width),
        outer.height.saturating_sub(inner.height),
    );
    let available = available_inner(work.size, frame);
    let scale = monitor.scale_factor();
    window.set_min_size(Some(PhysicalSize::new(
        ((900.0 * scale) as u32).min(available.width),
        ((600.0 * scale) as u32).min(available.height),
    )))?;
    let fitted = PhysicalSize::new(inner.width.min(available.width), inner.height.min(available.height));
    window.set_size(fitted)?;
    window.set_position(PhysicalPosition::new(
        work.position.x + (work.size.width.saturating_sub(fitted.width + frame.width) / 2) as i32,
        work.position.y + (work.size.height.saturating_sub(fitted.height + frame.height) / 2) as i32,
    ))?;
    Ok(())
}

pub fn run() {
    tauri::Builder::default()
        .on_window_event(|window, event| {
            if window.label() == "main"
                && matches!(event, tauri::WindowEvent::CloseRequested { .. })
            {
                // A debugger has no background receiver role. Native Close
                // ends this tool, including when WebView owns hidden helpers.
                window.app_handle().exit(0);
            }
        })
        .setup(|app| {
            if let Some(window) = app.get_webview_window("main") {
                if let Err(error) = fit_to_work_area(&window) {
                    eprintln!("Debugger window work-area adjustment failed: {error}");
                }
                window.show()?;
            }
            Ok(())
        })
        .run(tauri::generate_context!())
        .expect("error while running NearCast ControlPlane WS Debugger");
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn decorated_client_area_keeps_caption_and_frame_inside_work_area() {
        for (work, frame) in [
            (PhysicalSize::new(1920, 1040), PhysicalSize::new(16, 39)),
            (PhysicalSize::new(1920, 1000), PhysicalSize::new(32, 78)),
            (PhysicalSize::new(1280, 680), PhysicalSize::new(16, 39)),
        ] {
            let available = available_inner(work, frame);
            assert!(available.width + frame.width < work.width);
            assert!(available.height + frame.height < work.height);
        }
    }
}
