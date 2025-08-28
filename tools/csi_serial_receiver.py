#!/usr/bin/env python3
import serial
import time
import csv
import os
import logging
import threading
import tkinter as tk
from tkinter import ttk, messagebox, scrolledtext
from datetime import datetime
import queue

# Configure logging
logging.basicConfig(level=logging.INFO,
                    format='%(asctime)s - %(levelname)s - %(message)s',
                    handlers=[logging.FileHandler('csi_receiver.log'),
                             logging.StreamHandler()])

# Protocol definitions (must match ESP32 code)
PROTOCOL_START = 0xAA
PROTOCOL_END = 0x55
PROTOCOL_VERSION = 0x01

# Command definitions
CMD_START_CAPTURE = 0x01
CMD_STOP_CAPTURE = 0x02
CMD_ACK = 0x03
CMD_STATUS = 0x04

# System states
STATE_WAITING_FOR_START = 0
STATE_CAPTURING = 1
STATE_STOPPED = 2

class CSIReceiverUI:
    def __init__(self, root):
        self.root = root
        self.root.title("CSI Data Capture Tool")
        self.root.geometry("600x500")
        self.root.resizable(True, True)

        # Serial port variables
        self.serial_port = None
        self.connected = False
        self.capturing = False
        self.data_count = 0
        self.csv_file = None
        self.csv_writer = None
        self.current_file = ""
        self.csv_buffer = []
        self.buffer_size = 200
        self.receive_thread = None
        self.running = False
        self.system_state = STATE_WAITING_FOR_START
        self.data_queue = queue.Queue(maxsize=1000)
        self.processing_thread = None

        # Create UI elements
        self.create_widgets()

        # Start status update thread
        self.status_thread = threading.Thread(target=self.update_status, daemon=True)
        self.status_thread.start()
        self.processing_thread = threading.Thread(target=self.process_queue, daemon=True)
        self.processing_thread.start()

    def create_widgets(self):
        # Create main frame
        main_frame = ttk.Frame(self.root, padding="10")
        main_frame.pack(fill=tk.BOTH, expand=True)

        # Port selection frame
        port_frame = ttk.LabelFrame(main_frame, text="Serial Port Configuration", padding="10")
        port_frame.pack(fill=tk.X, pady=(0, 10))

        ttk.Label(port_frame, text="Port:").grid(row=0, column=0, sticky=tk.W, pady=5)
        self.port_var = tk.StringVar(value="COM13")
        port_entry = ttk.Entry(port_frame, textvariable=self.port_var, width=10)
        port_entry.grid(row=0, column=1, sticky=tk.W, pady=5)

        ttk.Label(port_frame, text="Baudrate:").grid(row=0, column=2, sticky=tk.W, padx=10, pady=5)
        self.baud_var = tk.StringVar(value="115200")
        baud_entry = ttk.Entry(port_frame, textvariable=self.baud_var, width=10)
        baud_entry.grid(row=0, column=3, sticky=tk.W, pady=5)

        self.connect_btn = ttk.Button(port_frame, text="Connect", command=self.toggle_connection)
        self.connect_btn.grid(row=0, column=4, padx=10, pady=5)

        # Control frame
        control_frame = ttk.LabelFrame(main_frame, text="Capture Control", padding="10")
        control_frame.pack(fill=tk.X, pady=(0, 10))

        self.start_btn = ttk.Button(control_frame, text="Start Capture", command=self.start_capture, state=tk.DISABLED)
        self.start_btn.pack(side=tk.LEFT, padx=5, pady=5)

        self.stop_btn = ttk.Button(control_frame, text="Stop Capture", command=self.stop_capture, state=tk.DISABLED)
        self.stop_btn.pack(side=tk.LEFT, padx=5, pady=5)

        self.save_btn = ttk.Button(control_frame, text="Save Data", command=self.save_data, state=tk.DISABLED)
        self.save_btn.pack(side=tk.LEFT, padx=5, pady=5)

        # Status frame
        status_frame = ttk.LabelFrame(main_frame, text="System Status", padding="10")
        status_frame.pack(fill=tk.X, pady=(0, 10))

        ttk.Label(status_frame, text="Connection Status:").grid(row=0, column=0, sticky=tk.W, pady=5)
        self.conn_status_var = tk.StringVar(value="Disconnected")
        ttk.Label(status_frame, textvariable=self.conn_status_var, foreground="red").grid(row=0, column=1, sticky=tk.W, pady=5)

        ttk.Label(status_frame, text="Capture State:").grid(row=1, column=0, sticky=tk.W, pady=5)
        self.capture_state_var = tk.StringVar(value="Waiting for start")
        ttk.Label(status_frame, textvariable=self.capture_state_var).grid(row=1, column=1, sticky=tk.W, pady=5)

        ttk.Label(status_frame, text="Data Captured:").grid(row=2, column=0, sticky=tk.W, pady=5)
        self.data_count_var = tk.StringVar(value="0 frames")
        ttk.Label(status_frame, textvariable=self.data_count_var).grid(row=2, column=1, sticky=tk.W, pady=5)

        ttk.Label(status_frame, text="Current File:").grid(row=3, column=0, sticky=tk.W, pady=5)
        self.file_var = tk.StringVar(value="Not saving")
        ttk.Label(status_frame, textvariable=self.file_var).grid(row=3, column=1, sticky=tk.W, pady=5)

        # Log frame
        log_frame = ttk.LabelFrame(main_frame, text="Log", padding="10")
        log_frame.pack(fill=tk.BOTH, expand=True, pady=(0, 10))

        self.log_text = scrolledtext.ScrolledText(log_frame, wrap=tk.WORD, height=10)
        self.log_text.pack(fill=tk.BOTH, expand=True)
        self.log_text.config(state=tk.DISABLED)

    def log_message(self, message):
        """Add message to log text widget with line limit"""
        self.log_text.config(state=tk.NORMAL)
        # Keep only last 1000 lines
        line_count = int(self.log_text.index('end-1c').split('.')[0])
        if line_count > 1000:
            self.log_text.delete('1.0', '2.0')
        self.log_text.insert(tk.END, message + "\n")
        self.log_text.see(tk.END)
        self.log_text.config(state=tk.DISABLED)

    def toggle_connection(self):
        """Connect or disconnect from serial port"""
        if not self.connected:
            try:
                self.serial_port = serial.Serial(
            port=self.port_var.get(),
            baudrate=int(self.baud_var.get()),
            timeout=0.5,
            inter_byte_timeout=0.1,
            parity=serial.PARITY_NONE,
            stopbits=serial.STOPBITS_ONE,
            bytesize=serial.EIGHTBITS
        )
                self.connected = True
                self.connect_btn.config(text="Disconnect")
                # 延迟2秒后启用开始按钮，确保下位机初始化完成
                self.root.after(2000, lambda: self.start_btn.config(state=tk.NORMAL))
                self.conn_status_var.set("Connected")
                self.conn_status_var.trace_add("write", lambda *args: self.update_status_color())
                self.log_message(f"Connected to {self.port_var.get()} at {self.baud_var.get()} baud")

                # Start receive thread
                self.running = True
                self.receive_thread = threading.Thread(target=self.receive_data, daemon=True)
                self.receive_thread.start()
            except Exception as e:
                messagebox.showerror("Connection Error", f"Failed to connect: {str(e)}")
                self.log_message(f"Connection error: {str(e)}")
        else:
            self.running = False
            if self.serial_port:
                self.serial_port.close()
                self.serial_port = None
            self.connected = False
            self.connect_btn.config(text="Connect")
            self.start_btn.config(state=tk.DISABLED)
            self.stop_btn.config(state=tk.DISABLED)
            self.conn_status_var.set("Disconnected")
            self.conn_status_var.trace_add("write", lambda *args: self.update_status_color())
            self.log_message("Disconnected from serial port")

    def update_status_color(self):
        """Update the color of connection status label"""
        # This is a bit tricky in tkinter, need to find the label and configure it
        for child in self.root.winfo_children():
            if isinstance(child, ttk.Frame):
                for subchild in child.winfo_children():
                    if isinstance(subchild, ttk.LabelFrame) and subchild.cget("text") == "Serial Port Configuration":
                        for label in subchild.winfo_children():
                            if isinstance(label, ttk.Label) and label.cget("textvariable") == self.conn_status_var:
                                if self.conn_status_var.get() == "Connected":
                                    label.config(foreground="green")
                                else:
                                    label.config(foreground="red")
                                return

    def start_capture(self):
        """Send start capture command to device"""
        if not self.connected:
            messagebox.showwarning("Not Connected", "Please connect to serial port first")
            return

        try:
            # Create command packet
            cmd_packet = [
                PROTOCOL_START,
                PROTOCOL_VERSION,
                CMD_START_CAPTURE,
                0x00,  # Placeholder for checksum
                PROTOCOL_END
            ]

            # Calculate checksum
            checksum = 0
            for b in cmd_packet[1:-2]:  # Skip start and end bytes
                checksum ^= b
            cmd_packet[3] = checksum

            # Send string command with retry
            command = "star\n"
            max_retries = 3
            retry_count = 0
            while retry_count < max_retries:
                try:
                    self.serial_port.write(command.encode('utf-8'))
                    self.serial_port.flush()
                    self.log_message(f"Sent start command (attempt {retry_count+1}): {command.strip()}")
                    # Wait for acknowledgment
                    time.sleep(0.5)
                    if self.system_state == STATE_CAPTURING:
                        break
                    retry_count += 1
                except Exception as e:
                    self.log_message(f"Failed to send command: {str(e)}")
                    retry_count += 1
                    time.sleep(0.5)
            if retry_count >= max_retries and self.system_state != STATE_CAPTURING:
                self.log_message("Failed to get acknowledgment from device after multiple attempts")
                messagebox.showerror("Communication Error", "No response from device. Check connection and try again.")
            self.start_btn.config(state=tk.DISABLED)
            self.stop_btn.config(state=tk.NORMAL)

            # Create new CSV file
            timestamp = datetime.now().strftime('%Y%m%d_%H%M%S')
            self.current_file = f'csi_data_{timestamp}.csv'
            self.csv_file = open(self.current_file, 'w', newline='')
            self.csv_writer = csv.writer(self.csv_file)
            self.csv_writer.writerow(['antenna_id', 'x_pos', 'y_pos', 'z_pos', 'timestamp', 'rssi', 'noise_floor', 'channel', 'data'])
            self.file_var.set(self.current_file)

        except Exception as e:
            messagebox.showerror("Error", f"Failed to send command: {str(e)}")
            self.log_message(f"Command error: {str(e)}")

    def stop_capture(self):
        """Send stop capture command to device"""
        if not self.connected:
            return

        try:
            # Send string stop command
            command = "stop\n"
            max_retries = 3
            retry_count = 0
            while retry_count < max_retries:
                try:
                    self.serial_port.write(command.encode('utf-8'))
                    self.serial_port.flush()
                    self.log_message(f"Sent stop command (attempt {retry_count+1}): {command.strip()}")
                    # Wait for acknowledgment
                    time.sleep(0.5)
                    if self.system_state == STATE_STOPPED:
                        break
                    retry_count += 1
                except Exception as e:
                    self.log_message(f"Failed to send command: {str(e)}")
                    retry_count += 1
                    time.sleep(0.5)
            if retry_count >= max_retries and self.system_state != STATE_STOPPED:
                self.log_message("Failed to get acknowledgment from device after multiple attempts")
                messagebox.showerror("Communication Error", "No response from device. Check connection and try again.")
            self.start_btn.config(state=tk.NORMAL)
            self.stop_btn.config(state=tk.DISABLED)

            # Close CSV file
            if self.csv_file:
                if self.csv_buffer:
                    self.csv_writer.writerows(self.csv_buffer)
                    self.csv_file.flush()
                self.csv_file.close()
            # Wait for processing thread to finish
            if self.processing_thread:
                self.processing_thread.join(timeout=1.0)
                self.csv_file = None
                self.csv_writer = None

        except Exception as e:
            messagebox.showerror("Error", f"Failed to send command: {str(e)}")
            self.log_message(f"Command error: {str(e)}")

    def save_data(self):
        """Manually save data (if needed)"""
        if self.csv_file:
            self.csv_file.flush()
            self.log_message("Data flushed to file")
            messagebox.showinfo("Saved", f"Data saved to {self.current_file}")
        else:
            messagebox.showwarning("No File", "No active capture file")

    def receive_data(self):
        """Thread to receive line-based data from serial port"""
        while self.running:
            if self.serial_port and self.serial_port.in_waiting > 0:
                try:
                    # Read line with timeout
                    line = self.serial_port.readline().decode('utf-8', errors='ignore').strip()
                    if line:
                        self.log_message(f"Received: {line}")
                        # Process ACK responses
                        if line.startswith("ACK:start"):
                            self.system_state = STATE_CAPTURING
                            self.capture_state_var.set("Capturing...")
                            self.log_message("Received start acknowledgment from device")
                        elif line.startswith("ACK:stop"):
                            self.system_state = STATE_STOPPED
                            self.capture_state_var.set("Stopped")
                            self.log_message("Received stop acknowledgment from device")
                        elif line.startswith("ACK:unknown"):
                            self.log_message("Device received unknown command")
                        elif line.startswith("CSI_DATA:"):
                            # Process CSI data line
                            self.process_csi_data(line)
                        else:
                            # Log other messages
                            self.log_message(f"Device message: {line}")
                except Exception as e:
                    self.log_message(f"Error reading serial data: {str(e)}")
            time.sleep(0.001)

    def process_packet(self, packet):
        try:
            self.data_queue.put(packet, block=False, timeout=0.1)
        except queue.Full:
            self.log_message("Data queue is full, dropping packet")

    def process_queue(self):
        while self.running:
            if not self.data_queue.empty():
                try:
                    packet = self.data_queue.get(timeout=0.1)
                except queue.Empty:
                    continue
                try:
                    self._process_packet(packet)
                except Exception as e:
                    self.log_message(f"Error processing packet: {str(e)}")
                self.data_queue.task_done()
            else:
                time.sleep(0.001)

    def _process_packet(self, packet):
        """Process received protocol packet"""
        if len(packet) < 5 or packet[0] != PROTOCOL_START or packet[-1] != PROTOCOL_END:
            self.log_message(f"Invalid packet format: {packet}")
            return

        # Extract packet components
        version = packet[1]
        cmd = packet[2]
        checksum = packet[-2]

        # Verify checksum
        calculated_checksum = 0
        for b in packet[1:-2]:
            calculated_checksum ^= b

        if calculated_checksum != checksum:
            self.log_message(f"Checksum mismatch: calculated {calculated_checksum:02X}, received {checksum:02X}")
            return

        # Process different commands
        if cmd == CMD_ACK:
            ack_cmd = packet[3]
            if ack_cmd == CMD_START_CAPTURE:
                self.log_message("Received acknowledgment for start command")
                self.capture_state_var.set("Capturing...")
                self.system_state = STATE_CAPTURING
            elif ack_cmd == CMD_STOP_CAPTURE:
                self.log_message("Received acknowledgment for stop command")
                self.capture_state_var.set("Stopped")
                self.system_state = STATE_STOPPED
            elif ack_cmd == CMD_STOP_CAPTURE:
                self.log_message("Received acknowledgment for stop command")
                self.capture_state_var.set("Stopped")
        elif cmd == CMD_STATUS:
            if len(packet) >= 8:
                state = packet[3]
                data_count = (packet[4] << 24) | (packet[5] << 16) | (packet[6] << 8) | packet[7]
                self.system_state = state
                self.data_count = data_count
                self.root.after(0, lambda: self.data_count_var.set(f"{data_count} frames"))

                # Update capture state
                if state == STATE_WAITING_FOR_START:
                    self.capture_state_var.set("Waiting for start")
                elif state == STATE_CAPTURING:
                    self.capture_state_var.set("Capturing...")
                elif state == STATE_STOPPED:
                    self.capture_state_var.set("Stopped")
        else:
            # This is likely CSI data
            if self.csv_writer:
                try:
                    # Extract CSV data from packet
                    csv_data = bytes(packet[4:-2]).decode('utf-8')
                    self.csv_buffer.append(csv_data.split(','))
                    if len(self.csv_buffer) >= self.buffer_size:
                        self.csv_writer.writerows(self.csv_buffer)
                        self.csv_buffer = []
                        self.csv_file.flush()
                        time.sleep(0.001)
                    if self.data_count % 100 == 0:  # 每100帧记录一次日志
                         self.root.after(0, lambda: self.log_message(f"Received CSI data frame {self.data_count}"))
                except Exception as e:
                    self.log_message(f"Error processing CSI data: {str(e)}")

    def update_status(self):
        """Thread to periodically request status from device"""
        while True:
            if self.connected and self.serial_port:
                try:
                    # Send status command
                    cmd_packet = [
                        PROTOCOL_START,
                        PROTOCOL_VERSION,
                        CMD_STATUS,
                        0x00,  # Checksum
                        PROTOCOL_END
                    ]

                    # Calculate checksum
                    checksum = 0
                    for b in cmd_packet[1:-2]:
                        checksum ^= b
                    cmd_packet[3] = checksum

                    self.serial_port.write(bytearray(cmd_packet))
                except Exception as e:
                    self.log_message(f"Error sending status command: {str(e)}")

            # Wait before next status request
            time.sleep(2)

    def on_closing(self):
        """Handle window closing"""
        self.running = False
        if self.serial_port:
            self.serial_port.close()
        if self.csv_file:
            self.csv_file.close()
        self.root.destroy()

if __name__ == "__main__":
    root = tk.Tk()
    app = CSIReceiverUI(root)
    root.protocol("WM_DELETE_WINDOW", app.on_closing)
    root.mainloop()