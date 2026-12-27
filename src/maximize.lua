function api.maximize_column()
  local window = hl.get_active_window()
  if not window or window.fullscreen ~= 0 or not window.layout then return end
  api._maximize_column()
end
