"""
dashboard.py — Ponto de entrada do dashboard SDN Mesh ESP32
"""

import streamlit as st
from streamlit_autorefresh import st_autorefresh

from serial_comm import init_state, read_serial
from ui import inject_css, render_sidebar, render_main


def main():
    st.set_page_config(
        page_title="SDN Mesh Dashboard",
        layout="wide",
        page_icon="📡",
        initial_sidebar_state="expanded",
    )

    init_state()
    st_autorefresh(interval=2000, key="autorefresh")
    read_serial()
    inject_css()

    is_connected = render_sidebar()
    render_main(is_connected)


if __name__ == "__main__":
    main()
